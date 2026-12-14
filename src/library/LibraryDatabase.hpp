#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace mmc::library {

struct AuthorizedFolder {
    std::string folderId;
    std::string name;
    int64_t addedAt = 0;
    int64_t lastSyncedAt = 0;
};

struct MediaItem {
    std::string fileId;
    std::string folderId;
    std::string filename;
    std::string title;
    int year = 0;
    int season = 0;
    int episode = 0;
    int tmdbId = 0;
    std::string posterPath;
    std::string backdropPath;
    std::string overview;
    double durationSec = 0.0;
    double resumeSec = 0.0;
    std::string subtitleFileId;
    std::string mediaType = "movie"; // "movie" or "episode"
    int64_t fileSize = 0;
    int64_t updatedAt = 0;
};

struct TvShow {
    int id = 0;
    int tmdbId = 0;
    std::string title;
    int year = 0;
    std::string overview;
    std::string posterPath;
    std::string backdropPath;
};

class LibraryDatabase {
public:
    LibraryDatabase();
    explicit LibraryDatabase(std::string dbPath);
    ~LibraryDatabase();

    LibraryDatabase(const LibraryDatabase&) = delete;
    LibraryDatabase& operator=(const LibraryDatabase&) = delete;

    bool open();
    void close();
    bool isOpen() const;

    // Authorized folders
    bool upsertAuthorizedFolder(const AuthorizedFolder& folder);
    bool removeAuthorizedFolder(const std::string& folderId);
    bool updateFolderSyncedAt(const std::string& folderId, int64_t timestamp);
    std::vector<AuthorizedFolder> getAuthorizedFolders();

    // Media items
    bool upsertMediaItem(const MediaItem& item);
    std::optional<MediaItem> getMediaItem(const std::string& fileId);
    std::vector<MediaItem> getAllMediaItems();
    std::vector<MediaItem> getMovies();
    std::vector<MediaItem> getContinueWatching(int limit = 16);
    std::vector<MediaItem> getEpisodesForShow(int tmdbId, const std::string& titleFallback);
    bool updatePlaybackProgress(const std::string& fileId,
                                double resumeSec,
                                double durationSec);
    bool deleteMissingFilesInFolder(const std::string& folderId,
                                    const std::vector<std::string>& activeFileIds);

    // TV Shows
    bool upsertTvShow(const TvShow& show);
    std::vector<TvShow> getTvShows();

private:
    bool createSchemaLocked();
    static MediaItem readMediaItemRow(sqlite3_stmt* stmt);

    std::string dbPath_;
    sqlite3* db_ = nullptr;
    mutable std::mutex mutex_;
};

} // namespace mmc::library
