#pragma once

#include "../platform/KeychainBridge.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

struct ImFont;

namespace mmc::ui {

struct UiFonts {
    ImFont* body = nullptr;
    ImFont* title = nullptr;
    ImFont* hero = nullptr;
    ImFont* small = nullptr;
};

struct AppCredentials {
    std::string googleClientId;
    std::string googleClientSecret;
    std::string googlePickerApiKey;
    std::string tmdbApiKey;
};

inline bool parseGoogleOAuthClientJson(const std::string& jsonText,
                                       std::string& outClientId,
                                       std::string& outClientSecret) {
    try {
        auto j = nlohmann::json::parse(jsonText);
        const nlohmann::json* obj = nullptr;
        if (j.contains("installed") && j["installed"].is_object()) {
            obj = &j["installed"];
        } else if (j.contains("web") && j["web"].is_object()) {
            obj = &j["web"];
        } else if (j.contains("client_id")) {
            obj = &j;
        }
        if (!obj) return false;

        std::string cid = obj->value("client_id", "");
        if (cid.empty()) return false;

        outClientId = cid;
        outClientSecret = obj->value("client_secret", "");
        return true;
    } catch (...) {
        return false;
    }
}

inline bool importGoogleOAuthClientJsonFile(const std::string& filePath,
                                            std::string& outClientId,
                                            std::string& outClientSecret) {
    std::ifstream ifs(filePath);
    if (!ifs.is_open()) return false;
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    return parseGoogleOAuthClientJson(content, outClientId, outClientSecret);
}

inline std::optional<std::string> findNewestGoogleClientJsonInDownloads() {
    namespace fs = std::filesystem;
    std::string dlDir = platform::getDownloadsDirectory();
    std::error_code ec;
    if (!fs::exists(dlDir, ec) || !fs::is_directory(dlDir, ec)) {
        return std::nullopt;
    }

    std::optional<std::string> bestPath;
    fs::file_time_type bestTime{};

    for (const auto& entry : fs::directory_iterator(dlDir, ec)) {
        if (ec || !entry.is_regular_file(ec)) continue;
        auto ext = entry.path().extension().string();
        if (ext != ".json") continue;
        auto fsize = entry.file_size(ec);
        if (ec || fsize == 0 || fsize > 65536) continue;

        std::string fname = entry.path().filename().string();
        bool likelyName = fname.rfind("client_secret", 0) == 0;

        if (!likelyName) {
            std::ifstream ifs(entry.path());
            if (!ifs.is_open()) continue;
            std::string body((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
            if (body.find("apps.googleusercontent.com") == std::string::npos) {
                continue;
            }
        }

        auto mtime = entry.last_write_time(ec);
        if (!bestPath.has_value() || mtime > bestTime) {
            bestTime = mtime;
            bestPath = entry.path().string();
        }
    }
    return bestPath;
}

} // namespace mmc::ui
