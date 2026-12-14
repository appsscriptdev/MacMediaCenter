#include "TmdbMetadata.hpp"
#include "../platform/KeychainBridge.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

namespace mmc::library {

namespace {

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

std::string trimWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (std::isspace(static_cast<unsigned char>(s[start])) || s[start] == '-' ||
            s[start] == '.')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (std::isspace(static_cast<unsigned char>(s[end - 1])) || s[end - 1] == '-' ||
            s[end - 1] == '.')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string collapseSpaces(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(c);
            prevSpace = false;
        }
    }
    return trimWhitespace(out);
}

std::string stripNoiseTags(const std::string& input) {
    static const std::regex kNoiseRegex(
        R"(\b(2160p|1080p|720p|480p|4K|UHD|BluRay|BDRip|BRRip|WEB-DL|WEBRip|HDTV|DVDRip|REMUX|HDR|HDR10|DoVi|DV|x264|x265|H264|H265|HEVC|AVC|AAC|AC3|EAC3|DTS|TrueHD|Atmos|10bit|8bit)\b.*$)",
        std::regex_constants::icase);
    std::string cleaned = std::regex_replace(input, kNoiseRegex, "");
    return collapseSpaces(cleaned);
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

void TmdbMetadata::setApiKey(const std::string& apiKey) {
    std::lock_guard<std::mutex> lock(mutex_);
    apiKey_ = apiKey;
}

std::string TmdbMetadata::apiKey() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return apiKey_;
}

ParsedMediaInfo TmdbMetadata::parseFilename(const std::string& filename) {
    ParsedMediaInfo info;

    // Strip extension
    std::string stem = std::filesystem::path(filename).stem().string();

    // Remove bracketed tags like [1080p] or [ReleaseGroup]
    static const std::regex kBracketRegex(R"(\[[^\]]*\])");
    stem = std::regex_replace(stem, kBracketRegex, " ");

    // Normalize dots and underscores to spaces
    for (char& c : stem) {
        if (c == '.' || c == '_') {
            c = ' ';
        }
    }
    stem = collapseSpaces(stem);

    // 1. Check for TV episode pattern: S01E02 or 1x02
    static const std::regex kTvRegex1(
        R"(^(.*?)\b[Ss](\d{1,2})\s*[Ee](\d{1,2})\b)",
        std::regex_constants::icase);
    static const std::regex kTvRegex2(
        R"(^(.*?)\b(\d{1,2})[xX](\d{2})\b)");

    std::smatch match;
    if (std::regex_search(stem, match, kTvRegex1) ||
        std::regex_search(stem, match, kTvRegex2)) {
        info.isEpisode = true;
        info.title = stripNoiseTags(match[1].str());
        try {
            info.season = std::stoi(match[2].str());
            info.episode = std::stoi(match[3].str());
        } catch (...) {
        }
        // Extract optional year in show title e.g. "Show Name (2020)"
        static const std::regex kParenYear(R"((.*?)\s*\(\s*(19\d{2}|20\d{2})\s*\)\s*$)");
        std::smatch ym;
        if (std::regex_match(info.title, ym, kParenYear)) {
            info.title = collapseSpaces(ym[1].str());
            try {
                info.year = std::stoi(ym[2].str());
            } catch (...) {
            }
        }
        if (info.title.empty()) {
            info.title = stem;
        }
        return info;
    }

    // 2. Check for Movie with year: "Movie Title (2019)" or "Movie Title 2019 ..."
    static const std::regex kMovieYearRegex(
        R"(^(.*?)\s*[\(\[]?(19\d{2}|20\d{2})[\)\]]?\b)");
    if (std::regex_search(stem, match, kMovieYearRegex)) {
        std::string candidateTitle = stripNoiseTags(match[1].str());
        if (!candidateTitle.empty()) {
            info.title = candidateTitle;
            try {
                info.year = std::stoi(match[2].str());
            } catch (...) {
            }
            return info;
        }
    }

    // 3. Fallback: strip noise tags from stem
    info.title = stripNoiseTags(stem);
    if (info.title.empty()) {
        info.title = stem;
    }
    return info;
}

std::string TmdbMetadata::httpGet(const std::string& url) {
    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string body;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteStr);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || code != 200) {
        return "";
    }
    return body;
}

bool TmdbMetadata::downloadImage(const std::string& baseUrl,
                                 const std::string& remotePath,
                                 const std::string& localDestPath) {
    if (remotePath.empty() || localDestPath.empty()) {
        return false;
    }
    if (std::filesystem::exists(localDestPath) &&
        std::filesystem::file_size(localDestPath) > 0) {
        return true;
    }

    const std::string url = baseUrl + remotePath;
    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string tmpPath = localDestPath + ".part";
    std::ofstream ofs(tmpPath, std::ios::binary);
    if (!ofs.is_open()) {
        curl_easy_cleanup(curl);
        return false;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ofs);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    ofs.close();

    if (res == CURLE_OK && code == 200 && std::filesystem::exists(tmpPath)) {
        std::error_code ec;
        std::filesystem::rename(tmpPath, localDestPath, ec);
        return !ec;
    }
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    return false;
}

bool TmdbMetadata::enrichMediaItem(MediaItem& item,
                                   std::optional<TvShow>& outShow) {
    outShow.reset();
    ParsedMediaInfo parsed = parseFilename(item.filename);

    item.title = parsed.title;
    if (parsed.year > 0) {
        item.year = parsed.year;
    }
    if (parsed.isEpisode) {
        item.mediaType = "episode";
        item.season = parsed.season;
        item.episode = parsed.episode;
    } else {
        item.mediaType = "movie";
    }

    std::string key;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        key = apiKey_;
    }

    if (key.empty() || parsed.title.empty()) {
        if (parsed.isEpisode) {
            TvShow s;
            s.title = item.title;
            s.year = item.year;
            outShow = std::move(s);
        }
        return false;
    }

    const std::string cacheKey =
        (parsed.isEpisode ? "tv:" : "movie:") + parsed.title + ":" +
        std::to_string(parsed.year);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = searchCache_.find(cacheKey);
        if (it != searchCache_.end()) {
            const auto& cached = it->second;
            item.tmdbId = cached.tmdbId;
            if (!cached.title.empty()) item.title = cached.title;
            if (cached.year > 0) item.year = cached.year;
            item.overview = cached.overview;
            item.posterPath = cached.localPosterPath;
            item.backdropPath = cached.localBackdropPath;
            if (parsed.isEpisode) {
                TvShow s;
                s.tmdbId = cached.tmdbId;
                s.title = item.title;
                s.year = item.year;
                s.overview = cached.overview;
                s.posterPath = cached.localPosterPath;
                s.backdropPath = cached.localBackdropPath;
                outShow = std::move(s);
            }
            return cached.tmdbId > 0;
        }
    }

    std::ostringstream url;
    if (parsed.isEpisode) {
        url << "https://api.themoviedb.org/3/search/tv?api_key=" << urlEncode(key)
            << "&query=" << urlEncode(parsed.title);
        if (parsed.year > 0) {
            url << "&first_air_date_year=" << parsed.year;
        }
    } else {
        url << "https://api.themoviedb.org/3/search/movie?api_key=" << urlEncode(key)
            << "&query=" << urlEncode(parsed.title);
        if (parsed.year > 0) {
            url << "&year=" << parsed.year;
        }
    }

    std::string body = httpGet(url.str());
    if (body.empty()) {
        if (parsed.isEpisode) {
            TvShow s;
            s.title = item.title;
            s.year = item.year;
            outShow = std::move(s);
        }
        return false;
    }

    CachedSearchResult result;
    try {
        auto j = nlohmann::json::parse(body);
        if (j.contains("results") && j["results"].is_array() &&
            !j["results"].empty()) {
            const auto& first = j["results"][0];
            result.tmdbId = first.value("id", 0);
            result.overview = first.value("overview", "");
            if (parsed.isEpisode) {
                result.title = first.value("name", parsed.title);
                std::string airDate = first.value("first_air_date", "");
                if (airDate.size() >= 4) {
                    try {
                        result.year = std::stoi(airDate.substr(0, 4));
                    } catch (...) {
                    }
                }
            } else {
                result.title = first.value("title", parsed.title);
                std::string relDate = first.value("release_date", "");
                if (relDate.size() >= 4) {
                    try {
                        result.year = std::stoi(relDate.substr(0, 4));
                    } catch (...) {
                    }
                }
            }

            if (first.contains("poster_path") && first["poster_path"].is_string()) {
                std::string remotePoster = first["poster_path"].get<std::string>();
                if (!remotePoster.empty() && result.tmdbId > 0) {
                    std::string localFile =
                        platform::getPosterCacheDirectory() + "/" +
                        (parsed.isEpisode ? "tv_" : "movie_") +
                        std::to_string(result.tmdbId) + ".jpg";
                    if (downloadImage("https://image.tmdb.org/t/p/w500",
                                      remotePoster, localFile)) {
                        result.localPosterPath = localFile;
                    }
                }
            }
            if (first.contains("backdrop_path") && first["backdrop_path"].is_string()) {
                std::string remoteBackdrop = first["backdrop_path"].get<std::string>();
                if (!remoteBackdrop.empty() && result.tmdbId > 0) {
                    std::string localFile =
                        platform::getPosterCacheDirectory() + "/" +
                        (parsed.isEpisode ? "tv_" : "movie_") +
                        std::to_string(result.tmdbId) + "_backdrop.jpg";
                    if (downloadImage("https://image.tmdb.org/t/p/w1280",
                                      remoteBackdrop, localFile)) {
                        result.localBackdropPath = localFile;
                    }
                }
            }
        }
    } catch (...) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        searchCache_[cacheKey] = result;
    }

    if (result.tmdbId > 0) {
        item.tmdbId = result.tmdbId;
        if (!result.title.empty()) item.title = result.title;
        if (result.year > 0) item.year = result.year;
        item.overview = result.overview;
        item.posterPath = result.localPosterPath;
        item.backdropPath = result.localBackdropPath;
    }

    if (parsed.isEpisode) {
        TvShow s;
        s.tmdbId = item.tmdbId;
        s.title = item.title;
        s.year = item.year;
        s.overview = item.overview;
        s.posterPath = item.posterPath;
        s.backdropPath = item.backdropPath;
        outShow = std::move(s);
    }

    return result.tmdbId > 0;
}

} // namespace mmc::library
