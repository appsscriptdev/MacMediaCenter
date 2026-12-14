#pragma once

#include "../drive/DriveClient.hpp"
#include "../library/LibraryDatabase.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace mmc::torrent {

enum class JobState {
    FetchingMetadata,
    Downloading,
    Paused,
    Uploading,
    CleaningUp,
    Completed,
    Failed,
    Cancelled
};

struct TorrentJobInfo {
    std::string id;
    std::string name;
    JobState state = JobState::FetchingMetadata;
    float downloadProgress = 0.0f;
    float uploadProgress = 0.0f;
    int64_t totalBytes = 0;
    int64_t downloadedBytes = 0;
    int64_t uploadedBytes = 0;
    int64_t uploadTotalBytes = 0;
    int64_t downloadRateBps = 0;
    int64_t uploadRateBps = 0;
    int numPeers = 0;
    int numSeeds = 0;
    std::string destinationDrivePath;
    std::string currentFile;
    std::string errorMessage;
    std::string targetRootFolderId;
    std::string targetRootFolderName;
};

class TorrentManager {
public:
    TorrentManager(drive::DriveClient& drive,
                   library::LibraryDatabase& db,
                   std::function<void()> onUploadAndSyncCompleted = nullptr);
    ~TorrentManager();

    TorrentManager(const TorrentManager&) = delete;
    TorrentManager& operator=(const TorrentManager&) = delete;

    bool initialize();
    void shutdown();

    bool addMagnet(const std::string& magnetUri,
                   const std::string& rootFolderId,
                   const std::string& rootFolderName,
                   std::string& errorOut);

    bool addTorrentFile(const std::string& torrentPath,
                        const std::string& rootFolderId,
                        const std::string& rootFolderName,
                        std::string& errorOut);

    void pauseOrResume(const std::string& jobId);
    void retryUpload(const std::string& jobId);
    void cancelAndDelete(const std::string& jobId);
    void clearFinished();

    std::vector<TorrentJobInfo> jobs() const;
    int activeCount() const;

private:
    struct InternalJob;
    struct SessionHolder;

    void workerLoop(std::stop_token st);
    void runUploadPipeline(std::shared_ptr<InternalJob> job, std::stop_token globalSt);

    drive::DriveClient& drive_;
    std::function<void()> onUploadAndSyncCompleted_;

    std::unique_ptr<SessionHolder> session_;
    mutable std::mutex jobsMutex_;
    std::vector<std::shared_ptr<InternalJob>> jobs_;
    std::atomic<uint64_t> jobCounter_{0};

    std::jthread worker_;
    std::vector<std::jthread> uploadThreads_;
};

} // namespace mmc::torrent
