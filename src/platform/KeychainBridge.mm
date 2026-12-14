#import "KeychainBridge.hpp"

#import <Cocoa/Cocoa.h>
#import <Foundation/Foundation.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mmc::platform {

namespace {

std::mutex gVaultMutex;
bool gVaultLoaded = false;
std::unordered_map<std::string, std::string> gVaultMap;

NSString* toNSString(const std::string& str) {
    return [[NSString alloc] initWithBytes:str.data()
                                    length:str.size()
                                  encoding:NSUTF8StringEncoding];
}

std::string ensureDirectory(NSSearchPathDirectory searchDir, NSString* relativePath) {
    @autoreleasepool {
        NSArray<NSString*>* paths =
            NSSearchPathForDirectoriesInDomains(searchDir, NSUserDomainMask, YES);
        NSString* base = paths.count > 0 ? paths[0] : NSTemporaryDirectory();
        NSString* full = [base stringByAppendingPathComponent:relativePath];
        NSFileManager* fm = [NSFileManager defaultManager];
        if (![fm fileExistsAtPath:full]) {
            [fm createDirectoryAtPath:full
                withIntermediateDirectories:YES
                                 attributes:nil
                                      error:nil];
        }
        return std::string([full UTF8String]);
    }
}

std::array<unsigned char, 32> deriveVaultKey() {
    uuid_t hostUuid{};
    struct timespec ts{0, 0};
    ::gethostuuid(hostUuid, &ts);

    std::string material = "com.macmediacenter.app.vault.v1:";
    material.append(reinterpret_cast<const char*>(hostUuid), sizeof(hostUuid));
    material.push_back(':');
    material.append(std::to_string(static_cast<unsigned long>(::getuid())));

    std::array<unsigned char, 32> key{};
    SHA256(reinterpret_cast<const unsigned char*>(material.data()),
           material.size(),
           key.data());
    return key;
}

std::string vaultFilePath() {
    return getAppSupportDirectory() + "/vault.enc";
}

bool decryptVaultFile(const std::string& path,
                      std::unordered_map<std::string, std::string>& outMap) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(ifs)),
                                    std::istreambuf_iterator<char>());
    // Magic(4) + IV(12) + Tag(16) = 32 bytes minimum
    if (data.size() < 32 || std::memcmp(data.data(), "MMC1", 4) != 0) {
        return false;
    }

    const unsigned char* iv = data.data() + 4;
    const unsigned char* tag = data.data() + 16;
    const unsigned char* ct = data.data() + 32;
    int ctLen = static_cast<int>(data.size() - 32);

    auto key = deriveVaultKey();
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    std::vector<unsigned char> pt(static_cast<size_t>(ctLen) + 16);
    int len = 0;
    int totalLen = 0;
    bool ok = true;

    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), iv) != 1) {
        ok = false;
    }

    if (ok && ctLen > 0) {
        if (EVP_DecryptUpdate(ctx, pt.data(), &len, ct, ctLen) != 1) {
            ok = false;
        } else {
            totalLen = len;
        }
    }

    if (ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16,
                                  const_cast<unsigned char*>(tag)) != 1) {
        ok = false;
    }

    if (ok) {
        if (EVP_DecryptFinal_ex(ctx, pt.data() + totalLen, &len) != 1) {
            ok = false;
        } else {
            totalLen += len;
        }
    }

    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return false;

    try {
        std::string jsonStr(reinterpret_cast<const char*>(pt.data()),
                            static_cast<size_t>(totalLen));
        auto j = nlohmann::json::parse(jsonStr);
        if (!j.is_object()) return false;
        outMap.clear();
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.value().is_string()) {
                outMap[it.key()] = it.value().get<std::string>();
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool encryptAndWriteVault(const std::unordered_map<std::string, std::string>& map) {
    nlohmann::json j = nlohmann::json::object();
    for (const auto& kv : map) {
        j[kv.first] = kv.second;
    }
    std::string plain = j.dump();

    std::array<unsigned char, 12> iv{};
    if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1) {
        return false;
    }

    auto key = deriveVaultKey();
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;

    std::vector<unsigned char> ct(plain.size() + 16);
    std::array<unsigned char, 16> tag{};
    int len = 0;
    int totalLen = 0;
    bool ok = true;

    if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), iv.data()) != 1) {
        ok = false;
    }

    if (ok && !plain.empty()) {
        if (EVP_EncryptUpdate(ctx, ct.data(), &len,
                              reinterpret_cast<const unsigned char*>(plain.data()),
                              static_cast<int>(plain.size())) != 1) {
            ok = false;
        } else {
            totalLen = len;
        }
    }

    if (ok && EVP_EncryptFinal_ex(ctx, ct.data() + totalLen, &len) != 1) {
        ok = false;
    } else if (ok) {
        totalLen += len;
    }

    if (ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag.data()) != 1) {
        ok = false;
    }

    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return false;

    std::string finalPath = vaultFilePath();
    std::string tmpPath = finalPath + ".tmp";

    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write("MMC1", 4);
        ofs.write(reinterpret_cast<const char*>(iv.data()), 12);
        ofs.write(reinterpret_cast<const char*>(tag.data()), 16);
        if (totalLen > 0) {
            ofs.write(reinterpret_cast<const char*>(ct.data()), totalLen);
        }
        if (!ofs.good()) return false;
    }

    ::chmod(tmpPath.c_str(), S_IRUSR | S_IWUSR);
    if (::rename(tmpPath.c_str(), finalPath.c_str()) != 0) {
        ::unlink(tmpPath.c_str());
        return false;
    }
    return true;
}

void ensureVaultLoadedLocked() {
    if (gVaultLoaded) return;
    gVaultLoaded = true;
    decryptVaultFile(vaultFilePath(), gVaultMap);
}

} // namespace

bool saveKeychainSecret(const std::string& account, const std::string& value) {
    std::lock_guard<std::mutex> lock(gVaultMutex);
    ensureVaultLoadedLocked();
    gVaultMap[account] = value;
    return encryptAndWriteVault(gVaultMap);
}

std::optional<std::string> loadKeychainSecret(const std::string& account) {
    std::lock_guard<std::mutex> lock(gVaultMutex);
    ensureVaultLoadedLocked();
    auto it = gVaultMap.find(account);
    if (it == gVaultMap.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool deleteKeychainSecret(const std::string& account) {
    std::lock_guard<std::mutex> lock(gVaultMutex);
    ensureVaultLoadedLocked();
    auto it = gVaultMap.find(account);
    if (it == gVaultMap.end()) {
        return true;
    }
    gVaultMap.erase(it);
    return encryptAndWriteVault(gVaultMap);
}

std::string getAppSupportDirectory() {
    return ensureDirectory(NSApplicationSupportDirectory, @"MacMediaCenter");
}

std::string getPosterCacheDirectory() {
    return ensureDirectory(NSCachesDirectory, @"MacMediaCenter/posters");
}

std::string getTorrentStagingDirectory() {
    return ensureDirectory(NSCachesDirectory, @"MacMediaCenter/torrents");
}

std::string getDownloadsDirectory() {
    @autoreleasepool {
        NSArray<NSString*>* paths =
            NSSearchPathForDirectoriesInDomains(NSDownloadsDirectory, NSUserDomainMask, YES);
        if (paths.count > 0) {
            return std::string([paths[0] UTF8String]);
        }
        return std::string([NSHomeDirectory() UTF8String]) + "/Downloads";
    }
}

void openExternalUrl(const std::string& url) {
    NSString* urlStr = toNSString(url);
    if (!urlStr) return;
    dispatch_async(dispatch_get_main_queue(), ^{
      NSURL* nsUrl = [NSURL URLWithString:urlStr];
      if (nsUrl) {
          [[NSWorkspace sharedWorkspace] openURL:nsUrl];
      }
    });
}

std::optional<std::string> openJsonFileDialog() {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.title = @"Select Google OAuth Client JSON";
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        panel.level = NSFloatingWindowLevel;
        panel.collectionBehavior =
            NSWindowCollectionBehaviorMoveToActiveSpace |
            NSWindowCollectionBehaviorFullScreenAuxiliary;
        panel.allowedContentTypes = @[ UTTypeJSON ];

        NSString* downloads = toNSString(getDownloadsDirectory());
        if (downloads) {
            panel.directoryURL = [NSURL fileURLWithPath:downloads];
        }

        if ([panel runModal] == NSModalResponseOK && panel.URL) {
            NSString* path = panel.URL.path;
            if (path) {
                return std::string([path UTF8String]);
            }
        }
        return std::nullopt;
    }
}

std::optional<std::string> openTorrentFileDialog() {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.title = @"Select Torrent File";
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        panel.level = NSFloatingWindowLevel;
        panel.collectionBehavior =
            NSWindowCollectionBehaviorMoveToActiveSpace |
            NSWindowCollectionBehaviorFullScreenAuxiliary;

        UTType* torrentType = [UTType typeWithFilenameExtension:@"torrent"];
        if (torrentType) {
            panel.allowedContentTypes = @[ torrentType ];
        }

        NSString* downloads = toNSString(getDownloadsDirectory());
        if (downloads) {
            panel.directoryURL = [NSURL fileURLWithPath:downloads];
        }

        if ([panel runModal] == NSModalResponseOK && panel.URL) {
            NSString* path = panel.URL.path;
            if (path) {
                return std::string([path UTF8String]);
            }
        }
        return std::nullopt;
    }
}

void bringAppToFront() {
    dispatch_async(dispatch_get_main_queue(), ^{
      [NSApp activateIgnoringOtherApps:YES];
    });
}

} // namespace mmc::platform
