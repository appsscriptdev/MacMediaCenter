#pragma once

#include <optional>
#include <string>

namespace mmc::platform {

bool saveKeychainSecret(const std::string& account, const std::string& value);
std::optional<std::string> loadKeychainSecret(const std::string& account);
bool deleteKeychainSecret(const std::string& account);

std::string getAppSupportDirectory();
std::string getPosterCacheDirectory();
std::string getTorrentStagingDirectory();
std::string getDownloadsDirectory();

void openExternalUrl(const std::string& url);
void bringAppToFront();
std::optional<std::string> openJsonFileDialog();
std::optional<std::string> openTorrentFileDialog();

} // namespace mmc::platform
