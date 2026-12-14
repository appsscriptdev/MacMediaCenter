#include "DriveClient.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace mmc::drive {

namespace {

constexpr const char* kDriveFilesEndpoint = "https://www.googleapis.com/drive/v3/files";
constexpr const char* kFolderMimeType = "application/vnd.google-apps.folder";
constexpr const char* kShortcutMimeType = "application/vnd.google-apps.shortcut";

int64_t unixNowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

size_t curlWriteStr(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* out = static_cast<std::string*>(userp);
    out->append(static_cast<const char*>(contents), size * nmemb);
    return size * nmemb;
}

size_t curlWriteFile(void* ptr, size_t size, size_t nmemb, void* stream) {
    auto* ofs = static_cast<std::ofstream*>(stream);
    ofs->write(static_cast<const char*>(ptr),
               static_cast<std::streamsize>(size * nmemb));
    return ofs->good() ? (size * nmemb) : 0;
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string urlEncode(const std::string& value) {
    CURL* curl = curl_easy_init();
    if (!curl) return value;
    char* enc = curl_easy_escape(curl, value.c_str(), static_cast<int>(value.size()));
    std::string out = enc ? enc : value;
    if (enc) curl_free(enc);
    curl_easy_cleanup(curl);
    return out;
}

} // namespace

DriveClient::DriveClient(auth::OAuthPKCE& oauth,
                         library::LibraryDatabase& db,
                         library::TmdbMetadata& tmdb)
    : oauth_(oauth), db_(db), tmdb_(tmdb) {}

DriveClient::~DriveClient() {
    cancelSync();
}

CrawlStatus DriveClient::status() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return status_;
}

void DriveClient::cancelSync() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    std::lock_guard<std::mutex> lock(statusMutex_);
    status_.isCrawling = false;
}

bool DriveClient::isVideoFile(const std::string& filename) {
    std::string ext = toLower(std::filesystem::path(filename).extension().string());
    return ext == ".mkv" || ext == ".mp4" || ext == ".mov" ||
           ext == ".avi" || ext == ".webm" || ext == ".m4v" ||
           ext == ".ts" || ext == ".m2ts" || ext == ".mpg" ||
           ext == ".mpeg" || ext == ".flv" || ext == ".wmv";
}

bool DriveClient::isVideoEntry(const DriveFileEntry& entry) {
    if (isVideoFile(entry.name)) {
        return true;
    }
    return entry.mimeType.rfind("video/", 0) == 0;
}

bool DriveClient::isSubtitleFile(const std::string& filename) {
    std::string ext = toLower(std::filesystem::path(filename).extension().string());
    return ext == ".srt" || ext == ".ass" || ext == ".ssa" || ext == ".vtt";
}

std::string DriveClient::normalizeStemForSubtitle(const std::string& filename,
                                                  bool stripLangSuffix) {
    std::string stem = toLower(std::filesystem::path(filename).stem().string());
    if (stripLangSuffix) {
        for (const char* suffix : {".en", ".eng", ".english", ".es", ".fr", ".de", ".ja"}) {
            std::string suf(suffix);
            if (stem.size() > suf.size() &&
                stem.compare(stem.size() - suf.size(), suf.size(), suf) == 0) {
                stem.resize(stem.size() - suf.size());
                break;
            }
        }
    }
    return stem;
}

std::string DriveClient::authorizedGet(const std::string& url, long& outHttpCode) {
    auto performOnce = [&](const std::string& token, long& codeOut) -> std::string {
        CURL* curl = curl_easy_init();
        if (!curl) {
            codeOut = 0;
            return "";
        }
        std::string body;
        struct curl_slist* headers = nullptr;
        std::string authHeader = "Authorization: Bearer " + token;
        headers = curl_slist_append(headers, authHeader.c_str());

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteStr);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &codeOut);

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            return "";
        }
        return body;
    };

    std::string token = oauth_.getValidAccessToken();
    if (token.empty()) {
        outHttpCode = 401;
        return "";
    }

    std::string body = performOnce(token, outHttpCode);
    if (outHttpCode == 401) {
        std::string refreshed = oauth_.forceRefreshAccessToken();
        if (!refreshed.empty()) {
            body = performOnce(refreshed, outHttpCode);
        }
    }
    return body;
}

bool DriveClient::listFolderChildren(const std::string& folderId,
                                     std::vector<DriveFileEntry>& outEntries,
                                     std::string& errorOut,
                                     std::stop_token st) {
    std::string pageToken;
    do {
        if (st.stop_requested()) {
            return false;
        }

        std::string query = "'" + folderId + "' in parents and trashed=false";
        std::ostringstream url;
        url << kDriveFilesEndpoint
            << "?q=" << urlEncode(query)
            << "&fields="
            << urlEncode("nextPageToken,files(id,name,mimeType,size,videoMediaMetadata,shortcutDetails)")
            << "&pageSize=1000"
            << "&supportsAllDrives=true"
            << "&includeItemsFromAllDrives=true";
        if (!pageToken.empty()) {
            url << "&pageToken=" << urlEncode(pageToken);
        }

        long httpCode = 0;
        std::string body = authorizedGet(url.str(), httpCode);
        if (httpCode != 200 || body.empty()) {
            errorOut = "Drive API request failed (HTTP " + std::to_string(httpCode) + ").";
            return false;
        }

        try {
            auto j = nlohmann::json::parse(body);
            pageToken = j.value("nextPageToken", "");

            if (j.contains("files") && j["files"].is_array()) {
                for (const auto& f : j["files"]) {
                    DriveFileEntry entry;
                    entry.id = f.value("id", "");
                    entry.name = f.value("name", "");
                    entry.mimeType = f.value("mimeType", "");
                    if (f.contains("shortcutDetails") &&
                        f["shortcutDetails"].is_object()) {
                        const auto& sd = f["shortcutDetails"];
                        entry.shortcutTargetId = sd.value("targetId", "");
                        entry.shortcutTargetMimeType = sd.value("targetMimeType", "");
                    }
                    if (f.contains("size")) {
                        if (f["size"].is_string()) {
                            try {
                                entry.size = std::stoll(f["size"].get<std::string>());
                            } catch (...) {
                            }
                        } else if (f["size"].is_number_integer()) {
                            entry.size = f["size"].get<int64_t>();
                        }
                    }
                    if (f.contains("videoMediaMetadata") &&
                        f["videoMediaMetadata"].is_object()) {
                        const auto& vmm = f["videoMediaMetadata"];
                        if (vmm.contains("durationMillis")) {
                            double ms = 0.0;
                            if (vmm["durationMillis"].is_string()) {
                                try {
                                    ms = std::stod(vmm["durationMillis"].get<std::string>());
                                } catch (...) {
                                }
                            } else if (vmm["durationMillis"].is_number()) {
                                ms = vmm["durationMillis"].get<double>();
                            }
                            entry.durationSec = ms / 1000.0;
                        }
                    }
                    if (!entry.id.empty() && !entry.name.empty()) {
                        outEntries.push_back(std::move(entry));
                    }
                }
            }
        } catch (const std::exception& e) {
            errorOut = std::string("Failed to parse Drive JSON: ") + e.what();
            return false;
        }
    } while (!pageToken.empty());

    return true;
}

void DriveClient::crawlFolderRecursive(
    const std::string& currentFolderId,
    const std::string& currentFolderName,
    const std::string& rootFolderId,
    std::unordered_set<std::string>& visitedFolders,
    std::vector<std::string>& activeFileIds,
    std::stop_token st) {
    if (st.stop_requested() || visitedFolders.contains(currentFolderId)) {
        return;
    }
    visitedFolders.insert(currentFolderId);

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_.foldersScanned++;
        status_.currentStatus = "Scanning " +
                                (currentFolderName.empty() ? currentFolderId : currentFolderName) +
                                "...";
    }

    std::vector<DriveFileEntry> children;
    std::string err;
    if (!listFolderChildren(currentFolderId, children, err, st)) {
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_.lastError = err;
        return;
    }

    // Separate subfolders, videos, and subtitles in this directory
    std::vector<DriveFileEntry> subfolders;
    std::vector<DriveFileEntry> videos;
    std::unordered_map<std::string, std::string> exactSubtitles;
    std::unordered_map<std::string, std::string> langStrippedSubtitles;

    for (const auto& entry : children) {
        if (entry.mimeType == kFolderMimeType) {
            subfolders.push_back(entry);
        } else if (entry.mimeType == kShortcutMimeType &&
                   !entry.shortcutTargetId.empty()) {
            if (entry.shortcutTargetMimeType == kFolderMimeType) {
                DriveFileEntry linkedFolder = entry;
                linkedFolder.id = entry.shortcutTargetId;
                linkedFolder.mimeType = kFolderMimeType;
                subfolders.push_back(std::move(linkedFolder));
            } else if (entry.shortcutTargetMimeType.rfind("video/", 0) == 0 ||
                       isVideoFile(entry.name)) {
                DriveFileEntry linkedVideo = entry;
                linkedVideo.id = entry.shortcutTargetId;
                linkedVideo.mimeType = entry.shortcutTargetMimeType;
                videos.push_back(std::move(linkedVideo));
            }
        } else if (isVideoEntry(entry)) {
            videos.push_back(entry);
        } else if (isSubtitleFile(entry.name)) {
            exactSubtitles[normalizeStemForSubtitle(entry.name, false)] = entry.id;
            langStrippedSubtitles[normalizeStemForSubtitle(entry.name, true)] = entry.id;
        }
    }

    for (const auto& vid : videos) {
        if (st.stop_requested()) return;

        activeFileIds.push_back(vid.id);
        {
            std::lock_guard<std::mutex> lock(statusMutex_);
            status_.videosFound++;
            status_.currentStatus = "Indexing " + vid.name;
        }

        // Preserve existing resume position & TMDB metadata if already indexed
        auto existing = db_.getMediaItem(vid.id);

        library::MediaItem item;
        item.fileId = vid.id;
        item.folderId = rootFolderId;
        item.filename = vid.name;
        item.fileSize = vid.size;
        item.durationSec = vid.durationSec;

        if (existing.has_value()) {
            item.resumeSec = existing->resumeSec;
            if (item.durationSec <= 0.0) {
                item.durationSec = existing->durationSec;
            }
            item.tmdbId = existing->tmdbId;
            item.posterPath = existing->posterPath;
            item.backdropPath = existing->backdropPath;
            item.overview = existing->overview;
            item.title = existing->title;
            item.year = existing->year;
            item.season = existing->season;
            item.episode = existing->episode;
            item.mediaType = existing->mediaType;
        }

        // Pair subtitle file in the same directory
        std::string vidStem = normalizeStemForSubtitle(vid.name, false);
        if (auto it = exactSubtitles.find(vidStem); it != exactSubtitles.end()) {
            item.subtitleFileId = it->second;
        } else if (auto it2 = langStrippedSubtitles.find(vidStem);
                   it2 != langStrippedSubtitles.end()) {
            item.subtitleFileId = it2->second;
        }

        bool needsEnrich = !existing.has_value() || existing->tmdbId == 0 ||
                           existing->posterPath.empty() ||
                           !std::filesystem::exists(existing->posterPath) ||
                           existing->backdropPath.empty() ||
                           !std::filesystem::exists(existing->backdropPath);
        if (needsEnrich) {
            std::optional<library::TvShow> maybeShow;
            if (tmdb_.enrichMediaItem(item, maybeShow)) {
                std::lock_guard<std::mutex> lock(statusMutex_);
                status_.metadataEnriched++;
            }
            if (maybeShow.has_value()) {
                db_.upsertTvShow(*maybeShow);
            }
        }

        db_.upsertMediaItem(item);
    }

    for (const auto& sub : subfolders) {
        if (st.stop_requested()) return;
        crawlFolderRecursive(sub.id, sub.name, rootFolderId, visitedFolders, activeFileIds, st);
    }
}

void DriveClient::startSyncAll(std::function<void()> onCompleted) {
    cancelSync();
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_ = CrawlStatus{};
        status_.isCrawling = true;
        status_.currentStatus = "Starting library sync...";
    }

    worker_ = std::jthread([this, cb = std::move(onCompleted)](std::stop_token st) {
        auto folders = db_.getAuthorizedFolders();
        for (const auto& folder : folders) {
            if (st.stop_requested()) break;
            std::unordered_set<std::string> visited;
            std::vector<std::string> activeIds;
            crawlFolderRecursive(
                folder.folderId, folder.name, folder.folderId, visited, activeIds, st);
            if (!st.stop_requested()) {
                db_.deleteMissingFilesInFolder(folder.folderId, activeIds);
                db_.updateFolderSyncedAt(folder.folderId, unixNowSeconds());
            }
        }

        {
            std::lock_guard<std::mutex> lock(statusMutex_);
            status_.isCrawling = false;
            if (status_.lastError.empty()) {
                status_.currentStatus = "Sync complete.";
            }
        }
        if (cb) {
            cb();
        }
    });
}

void DriveClient::startSyncFolder(const std::string& folderId,
                                  std::function<void()> onCompleted) {
    cancelSync();
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        status_ = CrawlStatus{};
        status_.isCrawling = true;
        status_.currentStatus = "Syncing folder...";
    }

    std::string folderName = folderId;
    for (const auto& f : db_.getAuthorizedFolders()) {
        if (f.folderId == folderId) {
            folderName = f.name;
            break;
        }
    }

    worker_ = std::jthread(
        [this, folderId, folderName, cb = std::move(onCompleted)](std::stop_token st) {
            std::unordered_set<std::string> visited;
            std::vector<std::string> activeIds;
            crawlFolderRecursive(folderId, folderName, folderId, visited, activeIds, st);
            if (!st.stop_requested()) {
                db_.deleteMissingFilesInFolder(folderId, activeIds);
                db_.updateFolderSyncedAt(folderId, unixNowSeconds());
            }

            {
                std::lock_guard<std::mutex> lock(statusMutex_);
                status_.isCrawling = false;
                if (status_.lastError.empty()) {
                    status_.currentStatus = "Sync complete.";
                }
            }
            if (cb) {
                cb();
            }
        });
}

bool DriveClient::downloadFileToPath(const std::string& fileId,
                                     const std::string& destPath) {
    if (fileId.empty() || destPath.empty()) {
        return false;
    }

    const std::string url =
        std::string(kDriveFilesEndpoint) + "/" + fileId + "?alt=media";

    auto attemptDownload = [&](const std::string& token, long& codeOut) -> bool {
        CURL* curl = curl_easy_init();
        if (!curl) {
            codeOut = 0;
            return false;
        }

        std::string tmpPath = destPath + ".part";
        std::ofstream ofs(tmpPath, std::ios::binary);
        if (!ofs.is_open()) {
            curl_easy_cleanup(curl);
            codeOut = 0;
            return false;
        }

        struct curl_slist* headers = nullptr;
        std::string authHeader = "Authorization: Bearer " + token;
        headers = curl_slist_append(headers, authHeader.c_str());

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteFile);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ofs);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &codeOut);

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        ofs.close();

        if (res == CURLE_OK && codeOut == 200) {
            std::error_code ec;
            std::filesystem::rename(tmpPath, destPath, ec);
            return !ec;
        }
        std::error_code ec;
        std::filesystem::remove(tmpPath, ec);
        return false;
    };

    std::string token = oauth_.getValidAccessToken();
    if (token.empty()) return false;

    long httpCode = 0;
    if (attemptDownload(token, httpCode)) {
        return true;
    }
    if (httpCode == 401) {
        std::string refreshed = oauth_.forceRefreshAccessToken();
        if (!refreshed.empty()) {
            return attemptDownload(refreshed, httpCode);
        }
    }
    return false;
}

DestinationPlan planDriveDestination(const std::string& filename) {
    DestinationPlan plan;
    auto parsed = library::TmdbMetadata::parseFilename(filename);
    std::string cleanTitle = parsed.title.empty() ? "Unknown" : parsed.title;

    if (parsed.isEpisode) {
        plan.preferredCategoryFolders = {"TV Shows", "TV", "Shows", "Series"};
        int seasonNum = std::max(1, parsed.season);
        char sBuf[32];
        std::snprintf(sBuf, sizeof(sBuf), "Season %02d", seasonNum);
        plan.nestedSubfolders = {cleanTitle, std::string(sBuf)};
        plan.displayPath = "TV Shows / " + cleanTitle + " / " + std::string(sBuf);
    } else {
        plan.preferredCategoryFolders = {"Movies", "Films"};
        std::string folderTitle = cleanTitle;
        if (parsed.year > 0) {
            folderTitle += " (" + std::to_string(parsed.year) + ")";
        }
        plan.nestedSubfolders = {folderTitle};
        plan.displayPath = "Movies / " + folderTitle;
    }
    return plan;
}

bool isLikelySampleVideo(const std::string& filename, int64_t fileSizeBytes) {
    std::string lower = toLower(filename);
    if (lower.find("sample") == std::string::npos) {
        return false;
    }
    return fileSizeBytes < 80LL * 1024LL * 1024LL;
}

std::string parseHeaderLocation(const std::string& rawHeaders) {
    std::istringstream iss(rawHeaders);
    std::string line;
    while (std::getline(iss, line)) {
        std::string lower = toLower(line);
        const std::string prefix = "location:";
        if (lower.rfind(prefix, 0) == 0) {
            std::string val = line.substr(prefix.size());
            size_t first = val.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return "";
            size_t last = val.find_last_not_of(" \t\r\n");
            return val.substr(first, last - first + 1);
        }
    }
    return "";
}

std::string DriveClient::findOrCreateSubfolder(
    const std::string& parentId,
    const std::vector<std::string>& preferredNames,
    std::string& errorOut,
    std::stop_token st) {
    if (parentId.empty() || preferredNames.empty()) {
        errorOut = "Invalid parent folder or name.";
        return "";
    }

    std::vector<DriveFileEntry> children;
    if (listFolderChildren(parentId, children, errorOut, st)) {
        for (const auto& preferred : preferredNames) {
            std::string targetLower = toLower(preferred);
            for (const auto& entry : children) {
                if (entry.mimeType == kFolderMimeType &&
                    toLower(entry.name) == targetLower) {
                    return entry.id;
                }
            }
        }
    }

    if (st.stop_requested()) {
        errorOut = "Cancelled.";
        return "";
    }

    // Create preferredNames[0]
    nlohmann::json bodyJson = {
        {"name", preferredNames.front()},
        {"mimeType", kFolderMimeType},
        {"parents", nlohmann::json::array({parentId})},
    };
    std::string bodyStr = bodyJson.dump();
    const std::string url =
        std::string(kDriveFilesEndpoint) + "?supportsAllDrives=true";

    auto attemptCreate = [&](const std::string& token,
                             long& codeOut,
                             std::string& respOut) -> bool {
        CURL* curl = curl_easy_init();
        if (!curl) return false;

        struct curl_slist* headers = nullptr;
        std::string authHdr = "Authorization: Bearer " + token;
        headers = curl_slist_append(headers, authHdr.c_str());
        headers = curl_slist_append(headers, "Content-Type: application/json");

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, bodyStr.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(bodyStr.size()));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteStr);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &respOut);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &codeOut);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return res == CURLE_OK;
    };

    std::string token = oauth_.getValidAccessToken();
    long httpCode = 0;
    std::string resp;
    if (!attemptCreate(token, httpCode, resp)) {
        errorOut = "Network error creating Drive folder.";
        return "";
    }
    if (httpCode == 401) {
        std::string refreshed = oauth_.forceRefreshAccessToken();
        if (!refreshed.empty()) {
            resp.clear();
            attemptCreate(refreshed, httpCode, resp);
        }
    }

    if (httpCode != 200 && httpCode != 201) {
        errorOut = "Failed to create Drive folder (HTTP " +
                   std::to_string(httpCode) + ").";
        return "";
    }

    try {
        auto j = nlohmann::json::parse(resp);
        return j.value("id", "");
    } catch (...) {
        errorOut = "Invalid JSON creating Drive folder.";
        return "";
    }
}

std::string DriveClient::resolveDestinationFolder(
    const std::string& rootFolderId,
    const std::string& rootFolderName,
    const std::string& filename,
    std::string& outDisplayPath,
    std::string& errorOut,
    std::stop_token st) {
    DestinationPlan plan = planDriveDestination(filename);
    outDisplayPath =
        (rootFolderName.empty() ? rootFolderId : rootFolderName) + " / " +
        plan.displayPath;

    std::string currentId = findOrCreateSubfolder(
        rootFolderId, plan.preferredCategoryFolders, errorOut, st);
    if (currentId.empty()) {
        return "";
    }

    for (const auto& sub : plan.nestedSubfolders) {
        if (st.stop_requested()) {
            errorOut = "Cancelled.";
            return "";
        }
        currentId = findOrCreateSubfolder(currentId, {sub}, errorOut, st);
        if (currentId.empty()) {
            return "";
        }
    }
    return currentId;
}

bool DriveClient::uploadFileResumable(
    const std::string& localPath,
    const std::string& remoteFilename,
    const std::string& parentFolderId,
    std::function<void(int64_t uploaded, int64_t total)> onProgress,
    std::stop_token st,
    std::string& outFileId,
    std::string& errorOut) {
    std::error_code ec;
    if (!std::filesystem::exists(localPath, ec)) {
        errorOut = "Local file missing: " + localPath;
        return false;
    }
    int64_t totalBytes = static_cast<int64_t>(std::filesystem::file_size(localPath, ec));
    if (ec) {
        errorOut = "Could not stat local file.";
        return false;
    }

    std::string ext = toLower(std::filesystem::path(remoteFilename).extension().string());
    std::string mimeType = "application/octet-stream";
    if (ext == ".mkv") mimeType = "video/x-matroska";
    else if (ext == ".mp4" || ext == ".m4v") mimeType = "video/mp4";
    else if (ext == ".mov") mimeType = "video/quicktime";
    else if (ext == ".avi") mimeType = "video/x-msvideo";
    else if (ext == ".webm") mimeType = "video/webm";
    else if (ext == ".srt" || ext == ".ass" || ext == ".ssa" || ext == ".vtt") {
        mimeType = "text/plain";
    }

    // 1. Initiate resumable upload session
    nlohmann::json meta = {
        {"name", remoteFilename},
        {"parents", nlohmann::json::array({parentFolderId})},
    };
    std::string metaBody = meta.dump();
    const std::string initUrl =
        "https://www.googleapis.com/upload/drive/v3/files"
        "?uploadType=resumable&supportsAllDrives=true";

    auto initiateSession = [&](const std::string& token,
                               long& codeOut,
                               std::string& sessionUriOut) -> bool {
        CURL* curl = curl_easy_init();
        if (!curl) return false;

        std::string rawHeaders;
        std::string respBody;
        struct curl_slist* headers = nullptr;
        std::string authHdr = "Authorization: Bearer " + token;
        std::string lenHdr = "X-Upload-Content-Length: " + std::to_string(totalBytes);
        std::string typeHdr = "X-Upload-Content-Type: " + mimeType;
        headers = curl_slist_append(headers, authHdr.c_str());
        headers = curl_slist_append(headers, "Content-Type: application/json; charset=UTF-8");
        headers = curl_slist_append(headers, lenHdr.c_str());
        headers = curl_slist_append(headers, typeHdr.c_str());

        curl_easy_setopt(curl, CURLOPT_URL, initUrl.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, metaBody.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(metaBody.size()));
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curlWriteStr);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &rawHeaders);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteStr);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &respBody);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

        CURLcode res = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &codeOut);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) return false;
        sessionUriOut = parseHeaderLocation(rawHeaders);
        return true;
    };

    std::string token = oauth_.getValidAccessToken();
    long initCode = 0;
    std::string sessionUri;
    if (!initiateSession(token, initCode, sessionUri)) {
        errorOut = "Network error starting Drive upload.";
        return false;
    }
    if (initCode == 401) {
        std::string refreshed = oauth_.forceRefreshAccessToken();
        if (!refreshed.empty()) {
            initiateSession(refreshed, initCode, sessionUri);
        }
    }
    if (initCode != 200 || sessionUri.empty()) {
        errorOut = "Failed to initiate Drive upload (HTTP " +
                   std::to_string(initCode) + ").";
        return false;
    }

    // 2. Stream file in 8 MiB chunks
    std::ifstream ifs(localPath, std::ios::binary);
    if (!ifs.is_open()) {
        errorOut = "Cannot open local file for upload.";
        return false;
    }

    constexpr int64_t kChunkSize = 8LL * 1024LL * 1024LL;
    std::vector<char> buf(static_cast<size_t>(kChunkSize));
    int64_t offset = 0;

    while (offset < totalBytes || totalBytes == 0) {
        if (st.stop_requested()) {
            errorOut = "Upload cancelled.";
            return false;
        }

        int64_t toRead = std::min(kChunkSize, totalBytes - offset);
        if (toRead > 0) {
            ifs.seekg(offset, std::ios::beg);
            ifs.read(buf.data(), static_cast<std::streamsize>(toRead));
            if (ifs.gcount() != toRead) {
                errorOut = "Failed reading local file chunk.";
                return false;
            }
        }

        bool chunkOk = false;
        long lastCode = 0;
        std::string lastResp;

        for (int attempt = 0; attempt < 3 && !st.stop_requested(); ++attempt) {
            std::string curToken = oauth_.getValidAccessToken();
            CURL* curl = curl_easy_init();
            if (!curl) break;

            lastResp.clear();
            struct curl_slist* headers = nullptr;
            std::string authHdr = "Authorization: Bearer " + curToken;
            std::string typeHdr = "Content-Type: " + mimeType;
            headers = curl_slist_append(headers, authHdr.c_str());
            headers = curl_slist_append(headers, typeHdr.c_str());

            if (totalBytes > 0) {
                int64_t endByte = offset + toRead - 1;
                std::string rangeHdr = "Content-Range: bytes " +
                                       std::to_string(offset) + "-" +
                                       std::to_string(endByte) + "/" +
                                       std::to_string(totalBytes);
                headers = curl_slist_append(headers, rangeHdr.c_str());
            }

            curl_easy_setopt(curl, CURLOPT_URL, sessionUri.c_str());
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, toRead > 0 ? buf.data() : "");
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                             static_cast<curl_off_t>(toRead));
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteStr);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &lastResp);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);

            CURLcode res = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &lastCode);
            curl_slist_free_all(headers);
            curl_easy_cleanup(curl);

            if (res == CURLE_OK &&
                (lastCode == 308 || lastCode == 200 || lastCode == 201)) {
                chunkOk = true;
                break;
            }
            if (lastCode == 401) {
                oauth_.forceRefreshAccessToken();
            } else {
                std::this_thread::sleep_for(std::chrono::seconds(1 + attempt));
            }
        }

        if (!chunkOk) {
            errorOut = "Drive chunk upload failed (HTTP " +
                       std::to_string(lastCode) + ").";
            return false;
        }

        offset += toRead;
        if (onProgress) {
            onProgress(offset, totalBytes);
        }

        if (lastCode == 200 || lastCode == 201 || totalBytes == 0) {
            try {
                auto j = nlohmann::json::parse(lastResp);
                outFileId = j.value("id", "");
            } catch (...) {
            }
            return true;
        }
    }

    return true;
}

} // namespace mmc::drive
