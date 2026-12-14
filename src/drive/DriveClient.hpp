#pragma once

#include "../auth/OAuthPKCE.hpp"
#include "../library/LibraryDatabase.hpp"
#include "../library/TmdbMetadata.hpp"

#include <atomic>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace mmc::drive {

struct CrawlStatus {
    bool isCrawling = false;
    int foldersScanned = 0;
    int videosFound = 0;
    int metadataEnriched = 0;
    std::string currentStatus;
    std::string lastError;
};

struct DestinationPlan {
    std::vector<std::string> preferredCategoryFolders;
    std::vector<std::string> nestedSubfolders;
    std::string displayPath;
};

DestinationPlan planDriveDestination(const std::string& filename);
bool isLikelySampleVideo(const std::string& filename, int64_t fileSizeBytes);
std::string parseHeaderLocation(const std::string& rawHeaders);

class DriveClient {
public:
    DriveClient(auth::OAuthPKCE& oauth,
                library::LibraryDatabase& db,
                library::TmdbMetadata& tmdb);
    ~DriveClient();

    DriveClient(const DriveClient&) = delete;
    DriveClient& operator=(const DriveClient&) = delete;

    void startSyncAll(std::function<void()> onCompleted = nullptr);
    void startSyncFolder(const std::string& folderId,
                         std::function<void()> onCompleted = nullptr);
    void cancelSync();

    CrawlStatus status() const;

    bool downloadFileToPath(const std::string& fileId,
                            const std::string& destPath);

    std::string findOrCreateSubfolder(
        const std::string& parentId,
        const std::vector<std::string>& preferredNames,
        std::string& errorOut,
        std::stop_token st);

    std::string resolveDestinationFolder(const std::string& rootFolderId,
                                         const std::string& rootFolderName,
                                         const std::string& filename,
                                         std::string& outDisplayPath,
                                         std::string& errorOut,
                                         std::stop_token st);

    bool uploadFileResumable(
        const std::string& localPath,
        const std::string& remoteFilename,
        const std::string& parentFolderId,
        std::function<void(int64_t uploaded, int64_t total)> onProgress,
        std::stop_token st,
        std::string& outFileId,
        std::string& errorOut);

    static bool isVideoFile(const std::string& filename);
    static bool isSubtitleFile(const std::string& filename);

private:
    struct DriveFileEntry {
        std::string id;
        std::string name;
        std::string mimeType;
        std::string shortcutTargetId;
        std::string shortcutTargetMimeType;
        int64_t size = 0;
        double durationSec = 0.0;
    };

    bool listFolderChildren(const std::string& folderId,
                            std::vector<DriveFileEntry>& outEntries,
                            std::string& errorOut,
                            std::stop_token st);

    void crawlFolderRecursive(const std::string& currentFolderId,
                              const std::string& currentFolderName,
                              const std::string& rootFolderId,
                              std::unordered_set<std::string>& visitedFolders,
                              std::vector<std::string>& activeFileIds,
                              std::stop_token st);

    std::string authorizedGet(const std::string& url, long& outHttpCode);

    static bool isVideoEntry(const DriveFileEntry& entry);
    static std::string normalizeStemForSubtitle(const std::string& filename,
                                                bool stripLangSuffix);

    auth::OAuthPKCE& oauth_;
    library::LibraryDatabase& db_;
    library::TmdbMetadata& tmdb_;

    mutable std::mutex statusMutex_;
    CrawlStatus status_;
    std::jthread worker_;
};

} // namespace mmc::drive
