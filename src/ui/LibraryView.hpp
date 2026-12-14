#pragma once

#include "../auth/OAuthPKCE.hpp"
#include "../drive/DriveClient.hpp"
#include "../input/GamepadManager.hpp"
#include "../library/LibraryDatabase.hpp"
#include "../platform/MetalRenderer.hpp"
#include "../torrent/TorrentManager.hpp"
#include "UiTheme.hpp"

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace mmc::ui {

struct LibraryCallbacks {
    std::function<void(const library::MediaItem&)> onPlayMedia;
    std::function<void()> onSignIn;
    std::function<void()> onSignOut;
    std::function<void()> onAddDriveFolder;
    std::function<void(const AppCredentials&)> onSaveCredentials;
    std::function<void()> onOpenSetupWizard;
    std::function<void()> onToggleFullscreen;
};

class LibraryView {
public:
    LibraryView(auth::OAuthPKCE& oauth,
                library::LibraryDatabase& db,
                drive::DriveClient& drive,
                torrent::TorrentManager& torrents,
                platform::MetalRenderer& renderer,
                const UiFonts& fonts,
                AppCredentials initialCreds,
                LibraryCallbacks callbacks);

    void markDirty();
    void updateCredentials(const AppCredentials& creds);
    void setStatusBanner(const std::string& msg, bool isError = false);
    void render(const input::GamepadFrameActions& gamepad,
                const input::GamepadManager& gamepadMgr,
                bool isFullscreen);

private:
    enum class Tab { Home, Movies, TvShows, Downloads, Folders, Settings };

    struct HeroTarget {
        bool isShow = false;
        library::MediaItem item;
        library::TvShow show;
    };

    void refreshCacheIfNeeded();
    void renderTopBar(const input::GamepadManager& gamepadMgr, bool isFullscreen);
    void renderHome();
    void renderHeroBillboard(const HeroTarget& target, float availW);
    void renderMovies();
    void renderTvShows();
    void renderShowEpisodes(const library::TvShow& show);
    void renderDownloads();
    void renderFolders();
    void renderSettings(const input::GamepadManager& gamepadMgr);

    bool drawLandscapeCard(const library::MediaItem& item,
                           float cardW,
                           float cardH,
                           bool* outFocused);
    bool drawPosterCard(const std::string& uniqueId,
                        const std::string& title,
                        int year,
                        const std::string& posterPath,
                        double resumeSec,
                        double durationSec,
                        float cardW,
                        float cardH,
                        bool* outFocused);

    static bool matchesFilter(const std::string& text, const std::string& query);
    static std::string formatDuration(double seconds);

    auth::OAuthPKCE& oauth_;
    library::LibraryDatabase& db_;
    drive::DriveClient& drive_;
    torrent::TorrentManager& torrents_;
    platform::MetalRenderer& renderer_;
    UiFonts fonts_;
    LibraryCallbacks callbacks_;

    Tab activeTab_ = Tab::Home;
    char searchBuf_[128] = {};
    char magnetBuf_[1024] = {};
    int selectedTargetFolderIdx_ = 0;

    char clientIdBuf_[256] = {};
    char clientSecretBuf_[256] = {};
    char pickerKeyBuf_[256] = {};
    char tmdbKeyBuf_[256] = {};

    bool dirty_ = true;
    bool wasCrawling_ = false;
    int lastCrawlVideosFound_ = 0;
    std::vector<library::MediaItem> continueWatching_;
    std::vector<library::MediaItem> movies_;
    std::vector<library::TvShow> shows_;
    std::vector<library::AuthorizedFolder> folders_;
    std::optional<library::TvShow> selectedShow_;
    std::vector<library::MediaItem> selectedShowEpisodes_;
    int selectedSeason_ = -1;

    std::optional<HeroTarget> spotlightTarget_;
    std::unordered_map<std::string, float> hoverAnim_;

    std::string statusBanner_;
    bool statusIsError_ = false;
};

} // namespace mmc::ui
