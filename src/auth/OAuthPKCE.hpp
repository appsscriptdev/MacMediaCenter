#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

namespace mmc::auth {

class OAuthPKCE {
public:
    OAuthPKCE();
    ~OAuthPKCE();

    OAuthPKCE(const OAuthPKCE&) = delete;
    OAuthPKCE& operator=(const OAuthPKCE&) = delete;

    void setClientCredentials(const std::string& clientId,
                              const std::string& clientSecret = "");
    std::string clientId() const;

    bool isAuthenticated() const;
    bool isAuthInProgress() const;
    std::string userEmail() const;

    // Synchronous OAuth 2.0 PKCE loopback flow (blocks until callback, timeout, or stop).
    bool authenticate(std::string& errorOut, std::stop_token st = {});

    // Asynchronous wrapper that runs authenticate() on a background std::jthread.
    void startAuthAsync(
        std::function<void(bool success, const std::string& error)> onFinished);
    void cancelAuth();

    // Thread-safe token retrieval; refreshes automatically if now >= expires_at - 60.
    std::string getValidAccessToken();
    std::string forceRefreshAccessToken();

    void signOut();

    // RFC 7636 PKCE helpers (public for unit testing).
    static std::string base64UrlEncode(const unsigned char* data, size_t len);
    static std::string generateCodeVerifier();
    static std::string generateCodeChallenge(const std::string& verifier);

private:
    bool loadFromKeychain();
    bool saveToKeychain() const;
    bool exchangeCodeForTokens(const std::string& code,
                               const std::string& codeVerifier,
                               const std::string& redirectUri,
                               std::string& errorOut);
    bool refreshTokensLocked(std::string& errorOut);
    static std::string extractEmailFromIdToken(const std::string& idToken);

    mutable std::mutex mutex_;
    std::string clientId_;
    std::string clientSecret_;
    std::string accessToken_;
    std::string refreshToken_;
    std::string email_;
    int64_t expiresAt_ = 0;

    std::atomic<bool> authInProgress_{false};
    std::jthread authThread_;
};

} // namespace mmc::auth
