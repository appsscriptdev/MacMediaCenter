#include "auth/OAuthPKCE.hpp"
#include "drive/DriveClient.hpp"
#include "library/LibraryDatabase.hpp"
#include "library/TmdbMetadata.hpp"
#include "platform/GooglePickerBridge.hpp"
#include "platform/KeychainBridge.hpp"
#include "ui/UiTheme.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

int main() {
    // 1. PKCE RFC 7636 test vector + verifier generation
    {
        const std::string verifier =
            "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
        const std::string expectedChallenge =
            "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
        const std::string actual = mmc::auth::OAuthPKCE::generateCodeChallenge(verifier);
        assert(actual == expectedChallenge);

        const std::string generated = mmc::auth::OAuthPKCE::generateCodeVerifier();
        assert(generated.size() == 43);
        assert(generated.find('=') == std::string::npos);
        assert(generated.find('+') == std::string::npos);
        assert(generated.find('/') == std::string::npos);
        std::cout << "[PASS] PKCE verifier & RFC 7636 SHA-256 challenge\n";
    }

    // 2. TMDB Filename regex parsing (open-source Blender Foundation film examples)
    {
        auto movie = mmc::library::TmdbMetadata::parseFilename(
            "Big.Buck.Bunny.2008.2160p.UHD.BluRay.x265.mkv");
        assert(!movie.isEpisode);
        assert(movie.title == "Big Buck Bunny");
        assert(movie.year == 2008);

        auto movieParen = mmc::library::TmdbMetadata::parseFilename(
            "Sintel (2010) [1080p].mp4");
        assert(!movieParen.isEpisode);
        assert(movieParen.title == "Sintel");
        assert(movieParen.year == 2010);

        auto ep = mmc::library::TmdbMetadata::parseFilename(
            "Blender.Open.Show.S01E09.1080p.WEB-DL.mkv");
        assert(ep.isEpisode);
        assert(ep.title == "Blender Open Show");
        assert(ep.season == 1);
        assert(ep.episode == 9);

        auto epAlt = mmc::library::TmdbMetadata::parseFilename(
            "Cosmos Laundromat 2x05 Episode.avi");
        assert(epAlt.isEpisode);
        assert(epAlt.title == "Cosmos Laundromat");
        assert(epAlt.season == 2);
        assert(epAlt.episode == 5);
        std::cout << "[PASS] Filename regex parsing (movies & TV episodes)\n";
    }

    // 3. SQLite LibraryDatabase CRUD round-trip
    {
        std::string tmpDb = "/tmp/mmc_test_library.db";
        std::error_code ec;
        std::filesystem::remove(tmpDb, ec);

        mmc::library::LibraryDatabase db(tmpDb);
        assert(db.open());

        mmc::library::AuthorizedFolder folder;
        folder.folderId = "fld_123";
        folder.name = "Movies";
        assert(db.upsertAuthorizedFolder(folder));
        assert(db.getAuthorizedFolders().size() == 1);

        mmc::library::MediaItem item;
        item.fileId = "file_abc";
        item.folderId = "fld_123";
        item.filename = "Tears.Of.Steel.2012.mkv";
        item.title = "Tears Of Steel";
        item.year = 2012;
        item.tmdbId = 131730;
        item.mediaType = "movie";
        item.durationSec = 734.0;
        item.resumeSec = 120.0;
        item.subtitleFileId = "sub_xyz";
        item.backdropPath = "/tmp/tos_backdrop.jpg";
        assert(db.upsertMediaItem(item));

        auto fetched = db.getMediaItem("file_abc");
        assert(fetched.has_value());
        assert(fetched->title == "Tears Of Steel");
        assert(fetched->subtitleFileId == "sub_xyz");
        assert(fetched->backdropPath == "/tmp/tos_backdrop.jpg");
        assert(db.getContinueWatching().size() == 1);

        assert(db.updatePlaybackProgress("file_abc", 240.0, 734.0));
        auto updated = db.getMediaItem("file_abc");
        assert(updated.has_value() && updated->resumeSec == 240.0);

        mmc::library::TvShow show;
        show.tmdbId = 99999;
        show.title = "Open Series";
        show.year = 2022;
        show.backdropPath = "/tmp/open_series_backdrop.jpg";
        assert(db.upsertTvShow(show));
        auto shows = db.getTvShows();
        assert(shows.size() == 1);
        assert(shows[0].backdropPath == "/tmp/open_series_backdrop.jpg");

        assert(db.removeAuthorizedFolder("fld_123"));
        assert(db.getAuthorizedFolders().empty());
        assert(!db.getMediaItem("file_abc").has_value());

        db.close();
        std::filesystem::remove(tmpDb, ec);
        std::cout << "[PASS] SQLite LibraryDatabase CRUD & backdropPath\n";
    }

    // 4. Google OAuth Client JSON parser
    {
        const std::string installedJson = R"JSON({
            "installed": {
                "client_id": "123456789012-exampleclientid.apps.googleusercontent.com",
                "client_secret": "example-client-secret-123",
                "redirect_uris": ["http://localhost"]
            }
        })JSON";
        std::string cid, csec;
        assert(mmc::ui::parseGoogleOAuthClientJson(installedJson, cid, csec));
        assert(cid == "123456789012-exampleclientid.apps.googleusercontent.com");
        assert(csec == "example-client-secret-123");

        std::string badCid, badSec;
        assert(!mmc::ui::parseGoogleOAuthClientJson("{\"foo\": 123}", badCid, badSec));
        std::cout << "[PASS] Google OAuth Client JSON parser\n";
    }

    // 5. Google Project Number extraction for Picker setAppId
    {
        assert(mmc::platform::extractGoogleProjectNumber(
                   "123456789012-exampleclientid.apps.googleusercontent.com") ==
               "123456789012");
        assert(mmc::platform::extractGoogleProjectNumber("invalid_id").empty());
        assert(mmc::platform::extractGoogleProjectNumber("abc-123").empty());
        std::cout << "[PASS] Google Project Number extraction\n";
    }

    // 6. AES-256-GCM Encrypted Local Vault round-trip
    {
        const std::string testKey = "__mmc_unit_test_key__";
        assert(mmc::platform::saveKeychainSecret(testKey, "secret_val_1"));
        auto v1 = mmc::platform::loadKeychainSecret(testKey);
        assert(v1.has_value() && *v1 == "secret_val_1");

        assert(mmc::platform::saveKeychainSecret(testKey, "secret_val_2"));
        auto v2 = mmc::platform::loadKeychainSecret(testKey);
        assert(v2.has_value() && *v2 == "secret_val_2");

        assert(mmc::platform::deleteKeychainSecret(testKey));
        auto v3 = mmc::platform::loadKeychainSecret(testKey);
        assert(!v3.has_value());
        std::cout << "[PASS] AES-256-GCM encrypted local vault CRUD\n";
    }

    // 7. Drive destination planning, sample filter, and Location header parsing
    {
        auto mPlan = mmc::drive::planDriveDestination("Elephants.Dream.2006.1080p.mkv");
        assert(!mPlan.preferredCategoryFolders.empty() &&
               mPlan.preferredCategoryFolders[0] == "Movies");
        assert(mPlan.nestedSubfolders.size() == 1 &&
               mPlan.nestedSubfolders[0] == "Elephants Dream (2006)");

        auto tvPlan = mmc::drive::planDriveDestination("Open.Series.S02E03.WEB-DL.mkv");
        assert(!tvPlan.preferredCategoryFolders.empty() &&
               tvPlan.preferredCategoryFolders[0] == "TV Shows");
        assert(tvPlan.nestedSubfolders.size() == 2 &&
               tvPlan.nestedSubfolders[0] == "Open Series" &&
               tvPlan.nestedSubfolders[1] == "Season 02");

        assert(mmc::drive::isLikelySampleVideo("sample.mkv", 25 * 1024 * 1024));
        assert(!mmc::drive::isLikelySampleVideo("Sample.2024.mkv", 1500LL * 1024 * 1024));
        assert(!mmc::drive::isLikelySampleVideo("Big.Buck.Bunny.2008.mkv", 10 * 1024 * 1024));

        std::string hdrs =
            "HTTP/2 200\r\n"
            "content-type: text/plain\r\n"
            "location: https://www.googleapis.com/upload/drive/v3/files?upload_id=abc123\r\n\r\n";
        assert(mmc::drive::parseHeaderLocation(hdrs) ==
               "https://www.googleapis.com/upload/drive/v3/files?upload_id=abc123");
        std::cout << "[PASS] Drive smart destination planning & upload helpers\n";
    }

    std::cout << "All macmediacenter_tests passed!\n";
    return 0;
}
