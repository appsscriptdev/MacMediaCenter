#include "OAuthPKCE.hpp"
#include "../platform/KeychainBridge.hpp"

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <vector>

namespace mmc::auth {

namespace {

constexpr const char* kTokenKeychainAccount = "google_oauth_tokens";
constexpr const char* kAuthEndpoint = "https://accounts.google.com/o/oauth2/v2/auth";
constexpr const char* kTokenEndpoint = "https://oauth2.googleapis.com/token";
constexpr const char* kOAuthScope =
    "openid email https://www.googleapis.com/auth/drive";
constexpr int kOAuthScopeVersion = 3;

int64_t unixNowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

size_t curlWriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* out = static_cast<std::string*>(userp);
    out->append(static_cast<const char*>(contents), size * nmemb);
    return size * nmemb;
}

std::string urlEncode(CURL* curl, const std::string& value) {
    char* encoded = curl_easy_escape(curl, value.c_str(), static_cast<int>(value.size()));
    if (!encoded) {
        return "";
    }
    std::string result(encoded);
    curl_free(encoded);
    return result;
}

std::string urlDecode(const std::string& str) {
    std::string out;
    out.reserve(str.size());
    for (size_t i = 0; i < str.size(); ++i) {
        if (str[i] == '%' && i + 2 < str.size()) {
            unsigned int val = 0;
            std::istringstream iss(str.substr(i + 1, 2));
            if (iss >> std::hex >> val) {
                out.push_back(static_cast<char>(val));
                i += 2;
                continue;
            }
        } else if (str[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(str[i]);
    }
    return out;
}

std::string getQueryParam(const std::string& query, const std::string& key) {
    size_t start = 0;
    while (start < query.size()) {
        size_t amp = query.find('&', start);
        if (amp == std::string::npos) {
            amp = query.size();
        }
        std::string pair = query.substr(start, amp - start);
        size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            if (urlDecode(pair.substr(0, eq)) == key) {
                return urlDecode(pair.substr(eq + 1));
            }
        }
        start = amp + 1;
    }
    return "";
}

std::string base64UrlDecode(const std::string& input) {
    std::string b64 = input;
    for (char& c : b64) {
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
    }
    while (b64.size() % 4 != 0) {
        b64.push_back('=');
    }

    static const std::array<int, 256> kDecTable = []() {
        std::array<int, 256> t{};
        t.fill(-1);
        const char* chars =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) {
            t[static_cast<unsigned char>(chars[i])] = i;
        }
        return t;
    }();

    std::string out;
    int val = 0;
    int valb = -8;
    for (unsigned char c : b64) {
        if (kDecTable[c] == -1) break;
        val = (val << 6) + kDecTable[c];
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

void sendHttpResponse(int clientFd,
                      int statusCode,
                      const std::string& statusText,
                      const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << statusCode << " " << statusText << "\r\n"
        << "Content-Type: text/html; charset=utf-8\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    std::string resp = oss.str();
    size_t sent = 0;
    while (sent < resp.size()) {
        ssize_t n = ::send(clientFd, resp.data() + sent, resp.size() - sent, 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
}

} // namespace

OAuthPKCE::OAuthPKCE() {
    loadFromKeychain();
}

OAuthPKCE::~OAuthPKCE() {
    cancelAuth();
}

void OAuthPKCE::setClientCredentials(const std::string& clientId,
                                     const std::string& clientSecret) {
    std::lock_guard<std::mutex> lock(mutex_);
    clientId_ = clientId;
    clientSecret_ = clientSecret;
}

std::string OAuthPKCE::clientId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clientId_;
}

bool OAuthPKCE::isAuthenticated() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !refreshToken_.empty() ||
           (!accessToken_.empty() && unixNowSeconds() < expiresAt_ - 60);
}

bool OAuthPKCE::isAuthInProgress() const {
    return authInProgress_.load();
}

std::string OAuthPKCE::userEmail() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return email_;
}

std::string OAuthPKCE::base64UrlEncode(const unsigned char* data, size_t len) {
    static const char* kB64 =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);

    for (size_t i = 0; i < len; i += 3) {
        uint32_t octetA = i < len ? data[i] : 0;
        uint32_t octetB = (i + 1) < len ? data[i + 1] : 0;
        uint32_t octetC = (i + 2) < len ? data[i + 2] : 0;
        uint32_t triple = (octetA << 16) | (octetB << 8) | octetC;

        out.push_back(kB64[(triple >> 18) & 0x3F]);
        out.push_back(kB64[(triple >> 12) & 0x3F]);
        if (i + 1 < len) {
            out.push_back(kB64[(triple >> 6) & 0x3F]);
        }
        if (i + 2 < len) {
            out.push_back(kB64[triple & 0x3F]);
        }
    }

    for (char& c : out) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    return out;
}

std::string OAuthPKCE::generateCodeVerifier() {
    std::array<unsigned char, 32> randomBytes{};
    if (RAND_bytes(randomBytes.data(), static_cast<int>(randomBytes.size())) != 1) {
        return "";
    }
    return base64UrlEncode(randomBytes.data(), randomBytes.size());
}

std::string OAuthPKCE::generateCodeChallenge(const std::string& verifier) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(verifier.data()),
           verifier.size(),
           digest.data());
    return base64UrlEncode(digest.data(), digest.size());
}

std::string OAuthPKCE::extractEmailFromIdToken(const std::string& idToken) {
    size_t dot1 = idToken.find('.');
    if (dot1 == std::string::npos) return "";
    size_t dot2 = idToken.find('.', dot1 + 1);
    if (dot2 == std::string::npos) return "";

    std::string payloadB64 = idToken.substr(dot1 + 1, dot2 - dot1 - 1);
    std::string payloadJson = base64UrlDecode(payloadB64);
    try {
        auto j = nlohmann::json::parse(payloadJson);
        if (j.contains("email") && j["email"].is_string()) {
            return j["email"].get<std::string>();
        }
    } catch (...) {
    }
    return "";
}

bool OAuthPKCE::loadFromKeychain() {
    auto raw = platform::loadKeychainSecret(kTokenKeychainAccount);
    if (!raw.has_value()) {
        return false;
    }
    try {
        auto j = nlohmann::json::parse(*raw);
        if (j.value("scope_version", 1) < kOAuthScopeVersion) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        accessToken_ = j.value("access_token", "");
        refreshToken_ = j.value("refresh_token", "");
        email_ = j.value("email", "");
        expiresAt_ = j.value("expires_at", int64_t{0});
        return !refreshToken_.empty() || !accessToken_.empty();
    } catch (...) {
        return false;
    }
}

bool OAuthPKCE::saveToKeychain() const {
    nlohmann::json j = {
        {"access_token", accessToken_},
        {"refresh_token", refreshToken_},
        {"email", email_},
        {"expires_at", expiresAt_},
        {"scope_version", kOAuthScopeVersion},
    };
    return platform::saveKeychainSecret(kTokenKeychainAccount, j.dump());
}

void OAuthPKCE::signOut() {
    std::lock_guard<std::mutex> lock(mutex_);
    accessToken_.clear();
    refreshToken_.clear();
    email_.clear();
    expiresAt_ = 0;
    platform::deleteKeychainSecret(kTokenKeychainAccount);
}

void OAuthPKCE::startAuthAsync(
    std::function<void(bool success, const std::string& error)> onFinished) {
    cancelAuth();
    authInProgress_.store(true);
    authThread_ = std::jthread([this, cb = std::move(onFinished)](std::stop_token st) {
        std::string err;
        bool ok = authenticate(err, st);
        authInProgress_.store(false);
        if (cb) {
            cb(ok, err);
        }
    });
}

void OAuthPKCE::cancelAuth() {
    if (authThread_.joinable()) {
        authThread_.request_stop();
        authThread_.join();
    }
    authInProgress_.store(false);
}

bool OAuthPKCE::authenticate(std::string& errorOut, std::stop_token st) {
    std::string cid;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cid = clientId_;
    }
    if (cid.empty()) {
        errorOut = "Google OAuth Client ID is not configured in Settings.";
        return false;
    }

    const std::string codeVerifier = generateCodeVerifier();
    if (codeVerifier.empty()) {
        errorOut = "Failed to generate PKCE code verifier.";
        return false;
    }
    const std::string codeChallenge = generateCodeChallenge(codeVerifier);

    std::array<unsigned char, 16> stateBytes{};
    RAND_bytes(stateBytes.data(), static_cast<int>(stateBytes.size()));
    const std::string expectedState = base64UrlEncode(stateBytes.data(), stateBytes.size());

    // 1. Bind ephemeral loopback socket on 127.0.0.1:0
    int serverFd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (serverFd < 0) {
        errorOut = "Failed to create loopback socket.";
        return false;
    }

    int opt = 1;
    ::setsockopt(serverFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (::bind(serverFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(serverFd);
        errorOut = "Failed to bind loopback socket on 127.0.0.1.";
        return false;
    }

    socklen_t addrLen = sizeof(addr);
    if (::getsockname(serverFd, reinterpret_cast<sockaddr*>(&addr), &addrLen) < 0) {
        ::close(serverFd);
        errorOut = "Failed to read assigned loopback port.";
        return false;
    }

    const uint16_t port = ntohs(addr.sin_port);
    if (::listen(serverFd, 4) < 0) {
        ::close(serverFd);
        errorOut = "Failed to listen on loopback socket.";
        return false;
    }

    const std::string redirectUri = "http://127.0.0.1:" + std::to_string(port);

    // 2. Build Google Authorization URL and open in default browser
    CURL* curl = curl_easy_init();
    if (!curl) {
        ::close(serverFd);
        errorOut = "Failed to initialize libcurl.";
        return false;
    }

    std::ostringstream authUrl;
    authUrl << kAuthEndpoint
            << "?client_id=" << urlEncode(curl, cid)
            << "&redirect_uri=" << urlEncode(curl, redirectUri)
            << "&response_type=code"
            << "&scope=" << urlEncode(curl, kOAuthScope)
            << "&code_challenge=" << urlEncode(curl, codeChallenge)
            << "&code_challenge_method=S256"
            << "&state=" << urlEncode(curl, expectedState)
            << "&access_type=offline"
            << "&prompt=consent";
    curl_easy_cleanup(curl);

    const std::string urlStr = authUrl.str();
    if (urlStr.find('\'') != std::string::npos) {
        ::close(serverFd);
        errorOut = "Invalid characters in authorization URL.";
        return false;
    }

    const std::string openCmd = "open '" + urlStr + "'";
    if (std::system(openCmd.c_str()) != 0) {
        ::close(serverFd);
        errorOut = "Failed to launch default browser for Google sign-in.";
        return false;
    }

    // 3. Wait for single callback GET /?code=...
    std::string authCode;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);

    while (!st.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        pollfd pfd{};
        pfd.fd = serverFd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 250);
        if (pr <= 0) {
            continue;
        }

        sockaddr_in clientAddr{};
        socklen_t clientLen = sizeof(clientAddr);
        int clientFd =
            ::accept(serverFd, reinterpret_cast<sockaddr*>(&clientAddr), &clientLen);
        if (clientFd < 0) {
            continue;
        }

        std::string reqBuf(4096, '\0');
        ssize_t bytesRead = ::recv(clientFd, reqBuf.data(), reqBuf.size() - 1, 0);
        if (bytesRead <= 0) {
            ::close(clientFd);
            continue;
        }
        reqBuf.resize(static_cast<size_t>(bytesRead));

        // Parse request line: "GET /?code=... HTTP/1.1"
        size_t lineEnd = reqBuf.find("\r\n");
        std::string firstLine =
            lineEnd == std::string::npos ? reqBuf : reqBuf.substr(0, lineEnd);

        size_t sp1 = firstLine.find(' ');
        size_t sp2 = (sp1 != std::string::npos) ? firstLine.find(' ', sp1 + 1)
                                                : std::string::npos;
        if (sp1 == std::string::npos || sp2 == std::string::npos) {
            sendHttpResponse(clientFd, 400, "Bad Request", "<h1>Bad Request</h1>");
            ::close(clientFd);
            continue;
        }

        std::string target = firstLine.substr(sp1 + 1, sp2 - sp1 - 1);
        if (target.rfind("/favicon.ico", 0) == 0) {
            sendHttpResponse(clientFd, 404, "Not Found", "");
            ::close(clientFd);
            continue;
        }

        size_t qPos = target.find('?');
        std::string query =
            (qPos != std::string::npos) ? target.substr(qPos + 1) : "";

        std::string errParam = getQueryParam(query, "error");
        if (!errParam.empty()) {
            sendHttpResponse(
                clientFd,
                200,
                "OK",
                "<!DOCTYPE html><html><body style='font-family:-apple-system,sans-serif;"
                "background:#14161a;color:#eee;text-align:center;padding:48px;'>"
                "<h2>Authentication Cancelled</h2>"
                "<p>You may close this tab and return to Mac Media Center.</p></body></html>");
            ::close(clientFd);
            ::close(serverFd);
            errorOut = "Google OAuth returned error: " + errParam;
            return false;
        }

        std::string codeParam = getQueryParam(query, "code");
        std::string stateParam = getQueryParam(query, "state");
        if (codeParam.empty()) {
            sendHttpResponse(clientFd, 400, "Bad Request", "<p>Missing code.</p>");
            ::close(clientFd);
            continue;
        }
        if (stateParam != expectedState) {
            sendHttpResponse(clientFd, 400, "Bad Request", "<p>Invalid state.</p>");
            ::close(clientFd);
            ::close(serverFd);
            errorOut = "OAuth state mismatch.";
            return false;
        }

        sendHttpResponse(
            clientFd,
            200,
            "OK",
            "<!DOCTYPE html><html><body style='font-family:-apple-system,sans-serif;"
            "background:#14161a;color:#eee;text-align:center;padding:48px;'>"
            "<h2>Authentication successful</h2>"
            "<p>Authentication successful, you may close this tab.</p>"
            "</body></html>");
        ::close(clientFd);
        authCode = std::move(codeParam);
        break;
    }

    ::close(serverFd);

    if (st.stop_requested()) {
        errorOut = "Authentication cancelled.";
        return false;
    }
    if (authCode.empty()) {
        errorOut = "Timed out waiting for Google OAuth callback.";
        return false;
    }

    return exchangeCodeForTokens(authCode, codeVerifier, redirectUri, errorOut);
}

bool OAuthPKCE::exchangeCodeForTokens(const std::string& code,
                                      const std::string& codeVerifier,
                                      const std::string& redirectUri,
                                      std::string& errorOut) {
    std::string cid;
    std::string csecret;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cid = clientId_;
        csecret = clientSecret_;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        errorOut = "Failed to initialize libcurl for token exchange.";
        return false;
    }

    std::ostringstream form;
    form << "code=" << urlEncode(curl, code)
         << "&client_id=" << urlEncode(curl, cid)
         << "&code_verifier=" << urlEncode(curl, codeVerifier)
         << "&redirect_uri=" << urlEncode(curl, redirectUri)
         << "&grant_type=authorization_code";
    if (!csecret.empty()) {
        form << "&client_secret=" << urlEncode(curl, csecret);
    }
    std::string postFields = form.str();

    std::string responseBody;
    curl_easy_setopt(curl, CURLOPT_URL, kTokenEndpoint);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, postFields.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        errorOut = std::string("Token exchange network error: ") + curl_easy_strerror(res);
        return false;
    }

    try {
        auto j = nlohmann::json::parse(responseBody);
        if (httpCode != 200 || !j.contains("access_token")) {
            errorOut = j.value("error_description",
                               j.value("error", "Token exchange failed."));
            return false;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        accessToken_ = j.value("access_token", "");
        if (j.contains("refresh_token") && j["refresh_token"].is_string()) {
            refreshToken_ = j["refresh_token"].get<std::string>();
        }
        int64_t expiresIn = j.value("expires_in", int64_t{3600});
        expiresAt_ = unixNowSeconds() + expiresIn;
        if (j.contains("id_token") && j["id_token"].is_string()) {
            std::string extracted = extractEmailFromIdToken(j["id_token"].get<std::string>());
            if (!extracted.empty()) {
                email_ = extracted;
            }
        }
        saveToKeychain();
        return true;
    } catch (const std::exception& e) {
        errorOut = std::string("Invalid token response JSON: ") + e.what();
        return false;
    }
}

bool OAuthPKCE::refreshTokensLocked(std::string& errorOut) {
    if (refreshToken_.empty() || clientId_.empty()) {
        errorOut = "Missing refresh token or client ID.";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        errorOut = "Failed to initialize libcurl for token refresh.";
        return false;
    }

    std::ostringstream form;
    form << "client_id=" << urlEncode(curl, clientId_)
         << "&refresh_token=" << urlEncode(curl, refreshToken_)
         << "&grant_type=refresh_token";
    if (!clientSecret_.empty()) {
        form << "&client_secret=" << urlEncode(curl, clientSecret_);
    }
    std::string postFields = form.str();

    std::string responseBody;
    curl_easy_setopt(curl, CURLOPT_URL, kTokenEndpoint);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, postFields.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        errorOut = std::string("Token refresh network error: ") + curl_easy_strerror(res);
        return false;
    }

    try {
        auto j = nlohmann::json::parse(responseBody);
        if (httpCode != 200 || !j.contains("access_token")) {
            errorOut = j.value("error_description",
                               j.value("error", "Token refresh failed."));
            return false;
        }

        accessToken_ = j.value("access_token", "");
        if (j.contains("refresh_token") && j["refresh_token"].is_string() &&
            !j["refresh_token"].get<std::string>().empty()) {
            refreshToken_ = j["refresh_token"].get<std::string>();
        }
        int64_t expiresIn = j.value("expires_in", int64_t{3600});
        expiresAt_ = unixNowSeconds() + expiresIn;
        saveToKeychain();
        return true;
    } catch (const std::exception& e) {
        errorOut = std::string("Invalid refresh JSON: ") + e.what();
        return false;
    }
}

std::string OAuthPKCE::getValidAccessToken() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!accessToken_.empty() && unixNowSeconds() < expiresAt_ - 60) {
        return accessToken_;
    }
    std::string err;
    if (refreshTokensLocked(err)) {
        return accessToken_;
    }
    return accessToken_;
}

std::string OAuthPKCE::forceRefreshAccessToken() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string err;
    if (refreshTokensLocked(err)) {
        return accessToken_;
    }
    return "";
}

} // namespace mmc::auth
