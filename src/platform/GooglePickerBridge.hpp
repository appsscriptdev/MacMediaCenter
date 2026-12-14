#pragma once

#include <cctype>
#include <functional>
#include <string>
#include <vector>

namespace mmc {

struct DriveFolder {
    std::string id;
    std::string name;
};

namespace platform {

inline std::string extractGoogleProjectNumber(const std::string& clientId) {
    size_t dash = clientId.find('-');
    if (dash == std::string::npos || dash == 0) {
        return "";
    }
    std::string prefix = clientId.substr(0, dash);
    for (unsigned char c : prefix) {
        if (!std::isdigit(c)) {
            return "";
        }
    }
    return prefix;
}

void openGoogleDriveFolderPicker(
    const std::string& accessToken,
    const std::string& apiKey,
    const std::string& appId,
    std::function<void(std::vector<DriveFolder>)> onSelected);

} // namespace platform
} // namespace mmc
