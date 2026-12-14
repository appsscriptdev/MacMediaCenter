#include "TorrentManager.hpp"
#include "../platform/KeychainBridge.hpp"

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/error_code.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/session_params.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_status.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <unordered_map>

namespace lt = libtorrent;
namespace fs = std::filesystem;

namespace mmc::torrent {

namespace {

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string stripSubLang(const std::string& filename) {
    std::string stem = toLowerAscii(fs::path(filename).stem().string());
    for (const char* suf : {".en", ".eng", ".english", ".es", ".fr", ".de", ".ja"}) {
        std::string s(suf);
        if (stem.size() > s.size() &&
            stem.compare(stem.size() - s.size(), s.size(), s) == 0) {
            stem.resize(stem.size() - s.size());
            break;
        }
    }
    return stem;
}

} // namespace

struct TorrentManager::SessionHolder {
    lt::session session;
    explicit SessionHolder(const lt::session_params& p) : session(p) {}
};

struct TorrentManager::InternalJob {
    TorrentJobInfo info;
    std::string stagingDir;
    lt::torrent_handle handle;
    std::stop_source uploadStopSource;
    bool uploadStarted = false;
};

TorrentManager::TorrentManager(drive::DriveClient& drive,
                               library::LibraryDatabase& db,
                               std::function<void()> onUploadAndSyncCompleted)
    : drive_(drive),
      onUploadAndSyncCompleted_(std::move(onUploadAndSyncCompleted)) {
    (void)db;
}

TorrentManager::~TorrentManager() {
    shutdown();
}

bool TorrentManager::initialize() {
    if (session_) return true;

    lt::settings_pack pack;
    pack.set_int(lt::settings_pack::alert_mask,
                 lt::alert_category::error | lt::alert_category::status);
    pack.set_bool(lt::settings_pack::enable_dht, true);
    pack.set_bool(lt::settings_pack::enable_lsd, true);
    pack.set_bool(lt::settings_pack::enable_upnp, true);
    pack.set_bool(lt::settings_pack::enable_natpmp, true);
    pack.set_str(lt::settings_pack::user_agent, "MacMediaCenter/1.0");
    pack.set_int(lt::settings_pack::connections_limit, 120);
    pack.set_int(lt::settings_pack::active_downloads, 3);
    pack.set_int(lt::settings_pack::active_seeds, 0);

    session_ = std::make_unique<SessionHolder>(lt::session_params(pack));
    worker_ = std::jthread([this](std::stop_token st) { workerLoop(st); });
    return true;
}

void TorrentManager::shutdown() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }

    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        for (auto& j : jobs_) {
            j->uploadStopSource.request_stop();
        }
    }

    for (auto& t : uploadThreads_) {
        if (t.joinable()) {
            t.request_stop();
            t.join();
        }
    }
    uploadThreads_.clear();

    if (session_) {
        session_.reset();
    }
}

bool TorrentManager::addMagnet(const std::string& magnetUri,
                               const std::string& rootFolderId,
                               const std::string& rootFolderName,
                               std::string& errorOut) {
    if (!session_ && !initialize()) {
        errorOut = "Torrent session failed to initialize.";
        return false;
    }
    if (rootFolderId.empty()) {
        errorOut = "Please authorize a Google Drive folder first.";
        return false;
    }

    lt::error_code ec;
    lt::add_torrent_params params = lt::parse_magnet_uri(magnetUri, ec);
    if (ec) {
        errorOut = "Invalid magnet link: " + ec.message();
        return false;
    }

    std::string jobId = "job_" + std::to_string(++jobCounter_);
    std::string staging = platform::getTorrentStagingDirectory() + "/" + jobId;
    fs::create_directories(staging, ec);
    params.save_path = staging;

    lt::torrent_handle handle = session_->session.add_torrent(params, ec);
    if (ec || !handle.is_valid()) {
        errorOut = "Failed to add magnet: " + ec.message();
        return false;
    }

    auto job = std::make_shared<InternalJob>();
    job->info.id = jobId;
    job->info.name = params.name.empty() ? "Fetching torrent metadata..." : params.name;
    job->info.state = JobState::FetchingMetadata;
    job->info.targetRootFolderId = rootFolderId;
    job->info.targetRootFolderName = rootFolderName;
    job->stagingDir = staging;
    job->handle = handle;

    std::lock_guard<std::mutex> lock(jobsMutex_);
    jobs_.insert(jobs_.begin(), job);
    return true;
}

bool TorrentManager::addTorrentFile(const std::string& torrentPath,
                                    const std::string& rootFolderId,
                                    const std::string& rootFolderName,
                                    std::string& errorOut) {
    if (!session_ && !initialize()) {
        errorOut = "Torrent session failed to initialize.";
        return false;
    }
    if (rootFolderId.empty()) {
        errorOut = "Please authorize a Google Drive folder first.";
        return false;
    }

    lt::error_code ec;
    auto ti = std::make_shared<lt::torrent_info>(torrentPath, ec);
    if (ec || !ti) {
        errorOut = "Invalid .torrent file: " + ec.message();
        return false;
    }

    std::string jobId = "job_" + std::to_string(++jobCounter_);
    std::string staging = platform::getTorrentStagingDirectory() + "/" + jobId;
    fs::create_directories(staging, ec);

    lt::add_torrent_params params;
    params.ti = ti;
    params.save_path = staging;

    lt::torrent_handle handle = session_->session.add_torrent(params, ec);
    if (ec || !handle.is_valid()) {
        errorOut = "Failed to start torrent: " + ec.message();
        return false;
    }

    auto job = std::make_shared<InternalJob>();
    job->info.id = jobId;
    job->info.name = ti->name();
    job->info.state = JobState::Downloading;
    job->info.totalBytes = ti->total_size();
    job->info.targetRootFolderId = rootFolderId;
    job->info.targetRootFolderName = rootFolderName;
    job->stagingDir = staging;
    job->handle = handle;

    std::lock_guard<std::mutex> lock(jobsMutex_);
    jobs_.insert(jobs_.begin(), job);
    return true;
}

void TorrentManager::pauseOrResume(const std::string& jobId) {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    for (auto& j : jobs_) {
        if (j->info.id != jobId || !j->handle.is_valid()) continue;
        if (j->info.state == JobState::Paused) {
            j->handle.unset_flags(lt::torrent_flags::paused);
            j->handle.set_flags(lt::torrent_flags::auto_managed);
            j->info.state = JobState::Downloading;
        } else if (j->info.state == JobState::Downloading ||
                   j->info.state == JobState::FetchingMetadata) {
            j->handle.unset_flags(lt::torrent_flags::auto_managed);
            j->handle.pause();
            j->info.state = JobState::Paused;
        }
        break;
    }
}

void TorrentManager::retryUpload(const std::string& jobId) {
    std::shared_ptr<InternalJob> target;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        for (auto& j : jobs_) {
            if (j->info.id == jobId && j->info.state == JobState::Failed) {
                j->info.state = JobState::Uploading;
                j->info.errorMessage.clear();
                j->uploadStopSource = std::stop_source{};
                target = j;
                break;
            }
        }
    }
    if (target) {
        uploadThreads_.emplace_back([this, target](std::stop_token st) {
            runUploadPipeline(target, st);
        });
    }
}

void TorrentManager::cancelAndDelete(const std::string& jobId) {
    std::shared_ptr<InternalJob> target;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        for (auto& j : jobs_) {
            if (j->info.id == jobId) {
                target = j;
                j->info.state = JobState::Cancelled;
                j->uploadStopSource.request_stop();
                if (session_ && j->handle.is_valid()) {
                    session_->session.remove_torrent(j->handle, lt::session::delete_files);
                    j->handle = lt::torrent_handle{};
                }
                break;
            }
        }
    }
    if (target && !target->stagingDir.empty()) {
        std::error_code ec;
        fs::remove_all(target->stagingDir, ec);
    }
}

void TorrentManager::clearFinished() {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    jobs_.erase(
        std::remove_if(jobs_.begin(), jobs_.end(), [](const auto& j) {
            return j->info.state == JobState::Completed ||
                   j->info.state == JobState::Cancelled;
        }),
        jobs_.end());
}

std::vector<TorrentJobInfo> TorrentManager::jobs() const {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    std::vector<TorrentJobInfo> out;
    out.reserve(jobs_.size());
    for (const auto& j : jobs_) {
        out.push_back(j->info);
    }
    return out;
}

int TorrentManager::activeCount() const {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    int count = 0;
    for (const auto& j : jobs_) {
        if (j->info.state == JobState::FetchingMetadata ||
            j->info.state == JobState::Downloading ||
            j->info.state == JobState::Uploading ||
            j->info.state == JobState::CleaningUp) {
            ++count;
        }
    }
    return count;
}

void TorrentManager::workerLoop(std::stop_token st) {
    while (!st.stop_requested()) {
        std::vector<std::shared_ptr<InternalJob>> toUpload;

        {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            for (auto& j : jobs_) {
                if (!j->handle.is_valid()) continue;
                if (j->info.state == JobState::Cancelled ||
                    j->info.state == JobState::Completed ||
                    j->info.state == JobState::Failed) {
                    continue;
                }

                lt::torrent_status ts = j->handle.status();
                if (!ts.name.empty()) {
                    j->info.name = ts.name;
                }

                j->info.totalBytes = ts.total_wanted;
                j->info.downloadedBytes = ts.total_wanted_done;
                j->info.downloadProgress = ts.progress;
                j->info.downloadRateBps = ts.download_payload_rate;
                j->info.numPeers = ts.num_peers;
                j->info.numSeeds = ts.num_seeds;

                if (ts.errc) {
                    j->info.state = JobState::Failed;
                    j->info.errorMessage = ts.errc.message();
                    continue;
                }

                if (ts.state == lt::torrent_status::downloading_metadata) {
                    j->info.state = JobState::FetchingMetadata;
                } else if (j->info.state != JobState::Paused &&
                           !j->uploadStarted) {
                    j->info.state = JobState::Downloading;
                }

                bool downloadDone = ts.is_seeding || ts.progress_ppm >= 1000000;
                if (downloadDone && !j->uploadStarted) {
                    j->uploadStarted = true;
                    j->info.downloadProgress = 1.0f;
                    j->info.downloadRateBps = 0;
                    j->info.state = JobState::Uploading;

                    // Remove from libtorrent session (keep files for upload)
                    session_->session.remove_torrent(j->handle);
                    j->handle = lt::torrent_handle{};
                    toUpload.push_back(j);
                }
            }
        }

        for (auto& job : toUpload) {
            uploadThreads_.emplace_back([this, job](std::stop_token uSt) {
                runUploadPipeline(job, uSt);
            });
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

void TorrentManager::runUploadPipeline(std::shared_ptr<InternalJob> job,
                                       std::stop_token globalSt) {
    struct UploadCandidate {
        fs::path localPath;
        std::string filename;
        int64_t size = 0;
        std::optional<fs::path> subtitlePath;
    };

    std::vector<UploadCandidate> candidates;
    std::error_code ec;

    if (!fs::exists(job->stagingDir, ec)) {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        job->info.state = JobState::Failed;
        job->info.errorMessage = "Staging directory missing.";
        return;
    }

    // Collect subtitles per directory so we can pair them with matching videos
    std::unordered_map<std::string, std::unordered_map<std::string, fs::path>> subsByDir;
    for (const auto& entry : fs::recursive_directory_iterator(job->stagingDir, ec)) {
        if (ec || !entry.is_regular_file(ec)) continue;
        std::string fname = entry.path().filename().string();
        if (drive::DriveClient::isSubtitleFile(fname)) {
            std::string dirKey = entry.path().parent_path().string();
            subsByDir[dirKey][stripSubLang(fname)] = entry.path();
        }
    }

    int64_t totalUploadSize = 0;
    for (const auto& entry : fs::recursive_directory_iterator(job->stagingDir, ec)) {
        if (ec || !entry.is_regular_file(ec)) continue;
        std::string fname = entry.path().filename().string();
        if (!drive::DriveClient::isVideoFile(fname)) continue;
        int64_t fsize = static_cast<int64_t>(entry.file_size(ec));
        if (drive::isLikelySampleVideo(fname, fsize)) continue;

        UploadCandidate cand;
        cand.localPath = entry.path();
        cand.filename = fname;
        cand.size = fsize;
        totalUploadSize += fsize;

        std::string dirKey = entry.path().parent_path().string();
        auto dirIt = subsByDir.find(dirKey);
        if (dirIt != subsByDir.end()) {
            std::string stem = toLowerAscii(entry.path().stem().string());
            auto subIt = dirIt->second.find(stem);
            if (subIt != dirIt->second.end()) {
                cand.subtitlePath = subIt->second;
                totalUploadSize += static_cast<int64_t>(fs::file_size(*cand.subtitlePath, ec));
            }
        }
        candidates.push_back(std::move(cand));
    }

    if (candidates.empty()) {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        job->info.state = JobState::Failed;
        job->info.errorMessage = "No video files found in downloaded torrent.";
        return;
    }

    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        job->info.uploadTotalBytes = totalUploadSize;
        job->info.uploadedBytes = 0;
        job->info.uploadProgress = 0.0f;
    }

    std::stop_token jobSt = job->uploadStopSource.get_token();
    int64_t completedFilesBytes = 0;
    auto uploadStart = std::chrono::steady_clock::now();

    for (const auto& cand : candidates) {
        if (globalSt.stop_requested() || jobSt.stop_requested()) {
            return;
        }

        std::string displayPath;
        std::string err;
        std::string destFolderId = drive_.resolveDestinationFolder(
            job->info.targetRootFolderId,
            job->info.targetRootFolderName,
            cand.filename,
            displayPath,
            err,
            jobSt);

        if (destFolderId.empty()) {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            job->info.state = JobState::Failed;
            job->info.errorMessage = err.empty() ? "Failed creating Drive folder." : err;
            return;
        }

        {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            job->info.destinationDrivePath = displayPath;
            job->info.currentFile = cand.filename;
        }

        std::string outFileId;
        bool ok = drive_.uploadFileResumable(
            cand.localPath.string(),
            cand.filename,
            destFolderId,
            [&](int64_t uploaded, int64_t /*total*/) {
                int64_t totalDone = completedFilesBytes + uploaded;
                auto elapsedMs = std::max<int64_t>(
                    1,
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - uploadStart)
                        .count());
                int64_t rate = (totalDone * 1000) / elapsedMs;
                std::lock_guard<std::mutex> lock(jobsMutex_);
                job->info.uploadedBytes = totalDone;
                job->info.uploadRateBps = rate;
                job->info.uploadProgress =
                    totalUploadSize > 0
                        ? static_cast<float>(totalDone) / static_cast<float>(totalUploadSize)
                        : 1.0f;
            },
            jobSt,
            outFileId,
            err);

        if (!ok) {
            std::lock_guard<std::mutex> lock(jobsMutex_);
            if (job->info.state != JobState::Cancelled) {
                job->info.state = JobState::Failed;
                job->info.errorMessage = err;
            }
            return;
        }
        completedFilesBytes += cand.size;

        if (cand.subtitlePath.has_value()) {
            std::string subName = cand.subtitlePath->filename().string();
            std::string subId;
            std::string subErr;
            if (drive_.uploadFileResumable(
                    cand.subtitlePath->string(), subName, destFolderId,
                    nullptr, jobSt, subId, subErr)) {
                completedFilesBytes +=
                    static_cast<int64_t>(fs::file_size(*cand.subtitlePath, ec));
            }
        }
    }

    // Clear local storage once all uploads are verified complete
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        job->info.state = JobState::CleaningUp;
        job->info.uploadRateBps = 0;
        job->info.uploadProgress = 1.0f;
    }

    fs::remove_all(job->stagingDir, ec);

    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        job->info.state = JobState::Completed;
        job->info.currentFile.clear();
    }

    drive_.startSyncAll(onUploadAndSyncCompleted_);
}

} // namespace mmc::torrent
