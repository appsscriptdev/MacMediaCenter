#include "LibraryDatabase.hpp"
#include "../platform/KeychainBridge.hpp"

#include <sqlite3.h>

#include <chrono>
#include <unordered_set>

namespace mmc::library {

namespace {

int64_t unixNowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string colText(sqlite3_stmt* stmt, int col) {
    const unsigned char* txt = sqlite3_column_text(stmt, col);
    return txt ? reinterpret_cast<const char*>(txt) : "";
}

} // namespace

LibraryDatabase::LibraryDatabase()
    : dbPath_(platform::getAppSupportDirectory() + "/library.db") {}

LibraryDatabase::LibraryDatabase(std::string dbPath) : dbPath_(std::move(dbPath)) {}

LibraryDatabase::~LibraryDatabase() {
    close();
}

bool LibraryDatabase::open() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        return true;
    }

    if (sqlite3_open(dbPath_.c_str(), &db_) != SQLITE_OK) {
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return false;
    }

    sqlite3_busy_timeout(db_, 5000);
    sqlite3_exec(db_, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr);

    return createSchemaLocked();
}

void LibraryDatabase::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool LibraryDatabase::isOpen() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return db_ != nullptr;
}

bool LibraryDatabase::createSchemaLocked() {
    const char* sql = R"SQL(
        CREATE TABLE IF NOT EXISTS authorized_folders (
            folder_id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            added_at INTEGER NOT NULL DEFAULT 0,
            last_synced_at INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS tv_shows (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            tmdb_id INTEGER NOT NULL DEFAULT 0,
            title TEXT NOT NULL,
            year INTEGER NOT NULL DEFAULT 0,
            overview TEXT NOT NULL DEFAULT '',
            poster_path TEXT NOT NULL DEFAULT '',
            backdrop_path TEXT NOT NULL DEFAULT '',
            UNIQUE(tmdb_id, title)
        );

        CREATE TABLE IF NOT EXISTS media_items (
            file_id TEXT PRIMARY KEY,
            folder_id TEXT NOT NULL,
            filename TEXT NOT NULL,
            title TEXT NOT NULL,
            year INTEGER NOT NULL DEFAULT 0,
            season INTEGER NOT NULL DEFAULT 0,
            episode INTEGER NOT NULL DEFAULT 0,
            tmdb_id INTEGER NOT NULL DEFAULT 0,
            poster_path TEXT NOT NULL DEFAULT '',
            backdrop_path TEXT NOT NULL DEFAULT '',
            overview TEXT NOT NULL DEFAULT '',
            duration_sec REAL NOT NULL DEFAULT 0,
            resume_sec REAL NOT NULL DEFAULT 0,
            subtitle_file_id TEXT NOT NULL DEFAULT '',
            media_type TEXT NOT NULL DEFAULT 'movie',
            file_size INTEGER NOT NULL DEFAULT 0,
            updated_at INTEGER NOT NULL DEFAULT 0
        );

        CREATE INDEX IF NOT EXISTS idx_media_folder ON media_items(folder_id);
        CREATE INDEX IF NOT EXISTS idx_media_tmdb ON media_items(tmdb_id);
        CREATE INDEX IF NOT EXISTS idx_media_type ON media_items(media_type);
    )SQL";

    char* errMsg = nullptr;
    int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &errMsg);
    if (errMsg) {
        sqlite3_free(errMsg);
    }
    if (rc != SQLITE_OK) {
        return false;
    }

    // Idempotent schema migrations for existing MVP databases
    sqlite3_exec(
        db_,
        "ALTER TABLE media_items ADD COLUMN backdrop_path TEXT NOT NULL DEFAULT '';",
        nullptr, nullptr, nullptr);
    sqlite3_exec(
        db_,
        "ALTER TABLE tv_shows ADD COLUMN backdrop_path TEXT NOT NULL DEFAULT '';",
        nullptr, nullptr, nullptr);
    return true;
}

bool LibraryDatabase::upsertAuthorizedFolder(const AuthorizedFolder& folder) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    const char* sql = R"SQL(
        INSERT INTO authorized_folders (folder_id, name, added_at, last_synced_at)
        VALUES (?, ?, ?, ?)
        ON CONFLICT(folder_id) DO UPDATE SET
            name = excluded.name;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    int64_t added = folder.addedAt > 0 ? folder.addedAt : unixNowSeconds();
    sqlite3_bind_text(stmt, 1, folder.folderId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, folder.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, added);
    sqlite3_bind_int64(stmt, 4, folder.lastSyncedAt);

    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

bool LibraryDatabase::removeAuthorizedFolder(const std::string& folderId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    sqlite3_exec(db_, "BEGIN TRANSACTION;", nullptr, nullptr, nullptr);

    {
        const char* delMedia = "DELETE FROM media_items WHERE folder_id = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, delMedia, -1, &stmt, nullptr) != SQLITE_OK) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        sqlite3_bind_text(stmt, 1, folderId.c_str(), -1, SQLITE_TRANSIENT);
        bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
    }

    {
        const char* delFolder = "DELETE FROM authorized_folders WHERE folder_id = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, delFolder, -1, &stmt, nullptr) != SQLITE_OK) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        sqlite3_bind_text(stmt, 1, folderId.c_str(), -1, SQLITE_TRANSIENT);
        bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
    }

    sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr);
    return true;
}

bool LibraryDatabase::updateFolderSyncedAt(const std::string& folderId,
                                           int64_t timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    const char* sql =
        "UPDATE authorized_folders SET last_synced_at = ? WHERE folder_id = ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt, 1, timestamp);
    sqlite3_bind_text(stmt, 2, folderId.c_str(), -1, SQLITE_TRANSIENT);
    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<AuthorizedFolder> LibraryDatabase::getAuthorizedFolders() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<AuthorizedFolder> out;
    if (!db_) return out;

    const char* sql =
        "SELECT folder_id, name, added_at, last_synced_at FROM authorized_folders "
        "ORDER BY added_at ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        AuthorizedFolder f;
        f.folderId = colText(stmt, 0);
        f.name = colText(stmt, 1);
        f.addedAt = sqlite3_column_int64(stmt, 2);
        f.lastSyncedAt = sqlite3_column_int64(stmt, 3);
        out.push_back(std::move(f));
    }
    sqlite3_finalize(stmt);
    return out;
}

MediaItem LibraryDatabase::readMediaItemRow(sqlite3_stmt* stmt) {
    MediaItem m;
    m.fileId = colText(stmt, 0);
    m.folderId = colText(stmt, 1);
    m.filename = colText(stmt, 2);
    m.title = colText(stmt, 3);
    m.year = sqlite3_column_int(stmt, 4);
    m.season = sqlite3_column_int(stmt, 5);
    m.episode = sqlite3_column_int(stmt, 6);
    m.tmdbId = sqlite3_column_int(stmt, 7);
    m.posterPath = colText(stmt, 8);
    m.overview = colText(stmt, 9);
    m.durationSec = sqlite3_column_double(stmt, 10);
    m.resumeSec = sqlite3_column_double(stmt, 11);
    m.subtitleFileId = colText(stmt, 12);
    m.mediaType = colText(stmt, 13);
    m.fileSize = sqlite3_column_int64(stmt, 14);
    m.updatedAt = sqlite3_column_int64(stmt, 15);
    m.backdropPath = colText(stmt, 16);
    return m;
}

bool LibraryDatabase::upsertMediaItem(const MediaItem& item) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    const char* sql = R"SQL(
        INSERT INTO media_items (
            file_id, folder_id, filename, title, year, season, episode,
            tmdb_id, poster_path, overview, duration_sec, resume_sec,
            subtitle_file_id, media_type, file_size, updated_at, backdrop_path
        ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(file_id) DO UPDATE SET
            folder_id = excluded.folder_id,
            filename = excluded.filename,
            title = excluded.title,
            year = excluded.year,
            season = excluded.season,
            episode = excluded.episode,
            tmdb_id = excluded.tmdb_id,
            poster_path = excluded.poster_path,
            overview = excluded.overview,
            duration_sec = CASE
                WHEN excluded.duration_sec > 0 THEN excluded.duration_sec
                ELSE media_items.duration_sec
            END,
            subtitle_file_id = excluded.subtitle_file_id,
            media_type = excluded.media_type,
            file_size = excluded.file_size,
            updated_at = excluded.updated_at,
            backdrop_path = CASE
                WHEN length(excluded.backdrop_path) > 0 THEN excluded.backdrop_path
                ELSE media_items.backdrop_path
            END;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    int64_t updated = item.updatedAt > 0 ? item.updatedAt : unixNowSeconds();
    sqlite3_bind_text(stmt, 1, item.fileId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, item.folderId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, item.filename.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, item.title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, item.year);
    sqlite3_bind_int(stmt, 6, item.season);
    sqlite3_bind_int(stmt, 7, item.episode);
    sqlite3_bind_int(stmt, 8, item.tmdbId);
    sqlite3_bind_text(stmt, 9, item.posterPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 10, item.overview.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(stmt, 11, item.durationSec);
    sqlite3_bind_double(stmt, 12, item.resumeSec);
    sqlite3_bind_text(stmt, 13, item.subtitleFileId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 14, item.mediaType.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 15, item.fileSize);
    sqlite3_bind_int64(stmt, 16, updated);
    sqlite3_bind_text(stmt, 17, item.backdropPath.c_str(), -1, SQLITE_TRANSIENT);

    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

std::optional<MediaItem> LibraryDatabase::getMediaItem(const std::string& fileId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return std::nullopt;

    const char* sql =
        "SELECT file_id, folder_id, filename, title, year, season, episode, "
        "tmdb_id, poster_path, overview, duration_sec, resume_sec, "
        "subtitle_file_id, media_type, file_size, updated_at, backdrop_path "
        "FROM media_items WHERE file_id = ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, fileId.c_str(), -1, SQLITE_TRANSIENT);

    std::optional<MediaItem> out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out = readMediaItemRow(stmt);
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<MediaItem> LibraryDatabase::getAllMediaItems() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<MediaItem> out;
    if (!db_) return out;

    const char* sql =
        "SELECT file_id, folder_id, filename, title, year, season, episode, "
        "tmdb_id, poster_path, overview, duration_sec, resume_sec, "
        "subtitle_file_id, media_type, file_size, updated_at, backdrop_path "
        "FROM media_items ORDER BY title ASC, season ASC, episode ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(readMediaItemRow(stmt));
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<MediaItem> LibraryDatabase::getMovies() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<MediaItem> out;
    if (!db_) return out;

    const char* sql =
        "SELECT file_id, folder_id, filename, title, year, season, episode, "
        "tmdb_id, poster_path, overview, duration_sec, resume_sec, "
        "subtitle_file_id, media_type, file_size, updated_at, backdrop_path "
        "FROM media_items WHERE media_type = 'movie' ORDER BY title ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(readMediaItemRow(stmt));
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<MediaItem> LibraryDatabase::getContinueWatching(int limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<MediaItem> out;
    if (!db_) return out;

    const char* sql =
        "SELECT file_id, folder_id, filename, title, year, season, episode, "
        "tmdb_id, poster_path, overview, duration_sec, resume_sec, "
        "subtitle_file_id, media_type, file_size, updated_at, backdrop_path "
        "FROM media_items "
        "WHERE resume_sec > 10.0 AND (duration_sec <= 0.0 OR resume_sec < duration_sec - 30.0) "
        "ORDER BY updated_at DESC LIMIT ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    sqlite3_bind_int(stmt, 1, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(readMediaItemRow(stmt));
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<MediaItem> LibraryDatabase::getEpisodesForShow(
    int tmdbId,
    const std::string& titleFallback) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<MediaItem> out;
    if (!db_) return out;

    const char* sql = nullptr;
    if (tmdbId > 0) {
        sql = "SELECT file_id, folder_id, filename, title, year, season, episode, "
              "tmdb_id, poster_path, overview, duration_sec, resume_sec, "
              "subtitle_file_id, media_type, file_size, updated_at, backdrop_path "
              "FROM media_items WHERE media_type = 'episode' AND tmdb_id = ? "
              "ORDER BY season ASC, episode ASC, filename ASC;";
    } else {
        sql = "SELECT file_id, folder_id, filename, title, year, season, episode, "
              "tmdb_id, poster_path, overview, duration_sec, resume_sec, "
              "subtitle_file_id, media_type, file_size, updated_at, backdrop_path "
              "FROM media_items WHERE media_type = 'episode' AND title = ? "
              "ORDER BY season ASC, episode ASC, filename ASC;";
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    if (tmdbId > 0) {
        sqlite3_bind_int(stmt, 1, tmdbId);
    } else {
        sqlite3_bind_text(stmt, 1, titleFallback.c_str(), -1, SQLITE_TRANSIENT);
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(readMediaItemRow(stmt));
    }
    sqlite3_finalize(stmt);
    return out;
}

bool LibraryDatabase::updatePlaybackProgress(const std::string& fileId,
                                             double resumeSec,
                                             double durationSec) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    const char* sql =
        "UPDATE media_items SET resume_sec = ?, "
        "duration_sec = CASE WHEN ? > 0 THEN ? ELSE duration_sec END, "
        "updated_at = ? "
        "WHERE file_id = ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_double(stmt, 1, resumeSec);
    sqlite3_bind_double(stmt, 2, durationSec);
    sqlite3_bind_double(stmt, 3, durationSec);
    sqlite3_bind_int64(stmt, 4, unixNowSeconds());
    sqlite3_bind_text(stmt, 5, fileId.c_str(), -1, SQLITE_TRANSIENT);

    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

bool LibraryDatabase::deleteMissingFilesInFolder(
    const std::string& folderId,
    const std::vector<std::string>& activeFileIds) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    std::unordered_set<std::string> keep(activeFileIds.begin(), activeFileIds.end());

    const char* selectSql = "SELECT file_id FROM media_items WHERE folder_id = ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, selectSql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, folderId.c_str(), -1, SQLITE_TRANSIENT);

    std::vector<std::string> toDelete;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        std::string fid = colText(stmt, 0);
        if (!keep.contains(fid)) {
            toDelete.push_back(std::move(fid));
        }
    }
    sqlite3_finalize(stmt);

    if (toDelete.empty()) {
        return true;
    }

    sqlite3_exec(db_, "BEGIN TRANSACTION;", nullptr, nullptr, nullptr);
    const char* delSql = "DELETE FROM media_items WHERE file_id = ?;";
    sqlite3_stmt* delStmt = nullptr;
    if (sqlite3_prepare_v2(db_, delSql, -1, &delStmt, nullptr) != SQLITE_OK) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    for (const auto& fid : toDelete) {
        sqlite3_reset(delStmt);
        sqlite3_clear_bindings(delStmt);
        sqlite3_bind_text(delStmt, 1, fid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(delStmt);
    }
    sqlite3_finalize(delStmt);
    sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr);
    return true;
}

bool LibraryDatabase::upsertTvShow(const TvShow& show) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    const char* sql = R"SQL(
        INSERT INTO tv_shows (tmdb_id, title, year, overview, poster_path, backdrop_path)
        VALUES (?, ?, ?, ?, ?, ?)
        ON CONFLICT(tmdb_id, title) DO UPDATE SET
            year = CASE WHEN excluded.year > 0 THEN excluded.year ELSE tv_shows.year END,
            overview = CASE WHEN length(excluded.overview) > 0 THEN excluded.overview ELSE tv_shows.overview END,
            poster_path = CASE WHEN length(excluded.poster_path) > 0 THEN excluded.poster_path ELSE tv_shows.poster_path END,
            backdrop_path = CASE WHEN length(excluded.backdrop_path) > 0 THEN excluded.backdrop_path ELSE tv_shows.backdrop_path END;
    )SQL";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int(stmt, 1, show.tmdbId);
    sqlite3_bind_text(stmt, 2, show.title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, show.year);
    sqlite3_bind_text(stmt, 4, show.overview.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, show.posterPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, show.backdropPath.c_str(), -1, SQLITE_TRANSIENT);

    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

std::vector<TvShow> LibraryDatabase::getTvShows() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TvShow> out;
    if (!db_) return out;

    const char* sql =
        "SELECT id, tmdb_id, title, year, overview, poster_path, backdrop_path "
        "FROM tv_shows ORDER BY title ASC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        TvShow s;
        s.id = sqlite3_column_int(stmt, 0);
        s.tmdbId = sqlite3_column_int(stmt, 1);
        s.title = colText(stmt, 2);
        s.year = sqlite3_column_int(stmt, 3);
        s.overview = colText(stmt, 4);
        s.posterPath = colText(stmt, 5);
        s.backdropPath = colText(stmt, 6);
        out.push_back(std::move(s));
    }
    sqlite3_finalize(stmt);
    return out;
}

} // namespace mmc::library
