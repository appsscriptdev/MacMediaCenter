#pragma once

#include "LibraryDatabase.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace mmc::library {

struct ParsedMediaInfo {
    std::string title;
    int year = 0;
    int season = 0;
    int episode = 0;
    bool isEpisode = false;
};

class TmdbMetadata {
public:
    TmdbMetadata() = default;

    void setApiKey(const std::string& apiKey);
    std::string apiKey() const;

    // Parses movie/TV filenames using std::regex.
    static ParsedMediaInfo parseFilename(const std::string& filename);

    // Enriches a MediaItem from TMDB and caches poster JPEGs locally.
    bool enrichMediaItem(MediaItem& item, std::optional<TvShow>& outShow);

private:
    struct CachedSearchResult {
        int tmdbId = 0;
        std::string title;
        int year = 0;
        std::string overview;
        std::string localPosterPath;
        std::string localBackdropPath;
    };

    bool downloadImage(const std::string& baseUrl,
                       const std::string& remotePath,
                       const std::string& localDestPath);
    static std::string httpGet(const std::string& url);

    mutable std::mutex mutex_;
    std::string apiKey_;
    std::unordered_map<std::string, CachedSearchResult> searchCache_;
};

} // namespace mmc::library
