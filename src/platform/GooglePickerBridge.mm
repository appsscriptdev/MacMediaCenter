#include "GooglePickerBridge.hpp"
#include "KeychainBridge.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace mmc::platform {

namespace {

std::atomic<uint64_t> gPickerSessionCounter{0};

std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

void sendResponse(int clientFd,
                  int statusCode,
                  const std::string& statusText,
                  const std::string& contentType,
                  const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << statusCode << " " << statusText << "\r\n"
        << "Content-Type: " << contentType << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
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

size_t parseContentLength(const std::string& headers) {
    std::istringstream iss(headers);
    std::string line;
    while (std::getline(iss, line)) {
        std::string lower = toLowerAscii(line);
        const std::string prefix = "content-length:";
        if (lower.rfind(prefix, 0) == 0) {
            std::string val = lower.substr(prefix.size());
            size_t first = val.find_first_not_of(" \t\r");
            if (first != std::string::npos) {
                try {
                    return static_cast<size_t>(std::stoul(val.substr(first)));
                } catch (...) {
                    return 0;
                }
            }
        }
    }
    return 0;
}

std::string buildPickerHtml(const std::string& accessToken,
                            const std::string& apiKey,
                            const std::string& appId) {
    std::string tokenJson = nlohmann::json(accessToken).dump();
    std::string apiKeyJson = nlohmann::json(apiKey).dump();
    std::string appIdJson = nlohmann::json(appId).dump();

    std::ostringstream html;
    html << "<!DOCTYPE html>\n"
         << "<html>\n"
         << "<head>\n"
         << "  <meta charset=\"utf-8\" />\n"
         << "  <title>Mac Media Center — Select Google Drive Folders</title>\n"
         << "  <style>\n"
         << "    html, body { margin: 0; padding: 0; width: 100%; height: 100%;\n"
         << "      background: #0a0b0f; color: #f0f2f7;\n"
         << "      font-family: -apple-system, BlinkMacSystemFont, sans-serif;\n"
         << "      display: flex; align-items: center; justify-content: center; }\n"
         << "    .card { text-align: center; padding: 36px; max-width: 520px;\n"
         << "      background: #14161e; border-radius: 14px; border: 1px solid #262a38; }\n"
         << "    h2 { margin-top: 0; }\n"
         << "    .brand { color: #e50914; font-weight: 700; letter-spacing: 0.5px; }\n"
         << "    p { color: #9ea6b8; font-size: 15px; line-height: 1.5; }\n"
         << "    button { margin-top: 14px; padding: 11px 22px; border-radius: 8px;\n"
         << "      border: none; background: #e50914; color: #fff; font-size: 14px;\n"
         << "      font-weight: 600; cursor: pointer; }\n"
         << "    button:hover { background: #f61f2a; }\n"
         << "  </style>\n"
         << "</head>\n"
         << "<body>\n"
         << "  <div class=\"card\">\n"
         << "    <div class=\"brand\">MAC MEDIA CENTER</div>\n"
         << "    <h2 id=\"title\">Opening Google Drive Picker...</h2>\n"
         << "    <p id=\"detail\">Select one or more folders containing your movies or TV shows.</p>\n"
         << "    <button id=\"reopenBtn\" style=\"display:none\" onclick=\"createPicker()\">Reopen Picker</button>\n"
         << "  </div>\n"
         << "  <script>\n"
         << "    const OAUTH_TOKEN = " << tokenJson << ";\n"
         << "    const API_KEY = " << apiKeyJson << ";\n"
         << "    const APP_ID = " << appIdJson << ";\n"
         << "    let sent = false;\n"
         << "    async function sendResult(action, folders) {\n"
         << "      if (sent) return;\n"
         << "      sent = true;\n"
         << "      try {\n"
         << "        await fetch('/callback', {\n"
         << "          method: 'POST',\n"
         << "          headers: { 'Content-Type': 'application/json' },\n"
         << "          body: JSON.stringify({ action, folders })\n"
         << "        });\n"
         << "      } catch (e) {}\n"
         << "      if (action === 'picked' && folders.length > 0) {\n"
         << "        document.getElementById('title').innerText = 'Folders Authorized!';\n"
         << "        document.getElementById('detail').innerText =\n"
         << "          'Added ' + folders.length + ' folder(s). You may close this tab and return to Mac Media Center.';\n"
         << "      } else {\n"
         << "        document.getElementById('title').innerText = 'Selection Cancelled';\n"
         << "        document.getElementById('detail').innerText =\n"
         << "          'You may close this tab and return to Mac Media Center.';\n"
         << "      }\n"
         << "      document.getElementById('reopenBtn').style.display = 'none';\n"
         << "    }\n"
         << "    function createPicker() {\n"
         << "      try {\n"
         << "        document.getElementById('reopenBtn').style.display = 'inline-block';\n"
         << "        const view = new google.picker.DocsView(google.picker.ViewId.FOLDERS)\n"
         << "          .setIncludeFolders(true)\n"
         << "          .setSelectFolderEnabled(true)\n"
         << "          .setMimeTypes('application/vnd.google-apps.folder');\n"
         << "        const builder = new google.picker.PickerBuilder()\n"
         << "          .enableFeature(google.picker.Feature.MULTISELECT_ENABLED)\n"
         << "          .setOAuthToken(OAUTH_TOKEN)\n"
         << "          .setDeveloperKey(API_KEY)\n"
         << "          .setOrigin(window.location.protocol + '//' + window.location.host)\n"
         << "          .addView(view)\n"
         << "          .setCallback(function(data) {\n"
         << "            if (data.action === google.picker.Action.PICKED) {\n"
         << "              const folders = (data.docs || []).map(doc => ({\n"
         << "                id: String(doc.id || ''),\n"
         << "                name: String(doc.name || 'Untitled Folder')\n"
         << "              })).filter(f => f.id.length > 0);\n"
         << "              sendResult('picked', folders);\n"
         << "            } else if (data.action === google.picker.Action.CANCEL) {\n"
         << "              sendResult('cancel', []);\n"
         << "            }\n"
         << "          });\n"
         << "        if (APP_ID && APP_ID.length > 0) {\n"
         << "          builder.setAppId(APP_ID);\n"
         << "        }\n"
         << "        const picker = builder.build();\n"
         << "        picker.setVisible(true);\n"
         << "      } catch (e) {\n"
         << "        document.getElementById('title').innerText = 'Picker Error';\n"
         << "        document.getElementById('detail').innerText = e.message || String(e);\n"
         << "      }\n"
         << "    }\n"
         << "    function onApiLoad() { gapi.load('picker', { callback: createPicker }); }\n"
         << "    function onScriptError() {\n"
         << "      document.getElementById('title').innerText = 'Network Error';\n"
         << "      document.getElementById('detail').innerText = 'Could not load https://apis.google.com/js/api.js';\n"
         << "    }\n"
         << "  </script>\n"
         << "  <script async defer src=\"https://apis.google.com/js/api.js\"\n"
         << "          onload=\"onApiLoad()\" onerror=\"onScriptError()\"></script>\n"
         << "</body>\n"
         << "</html>\n";
    return html.str();
}

} // namespace

void openGoogleDriveFolderPicker(
    const std::string& accessToken,
    const std::string& apiKey,
    const std::string& appId,
    std::function<void(std::vector<DriveFolder>)> onSelected) {
    uint64_t mySessionId = ++gPickerSessionCounter;

    std::thread([mySessionId,
                 accessToken,
                 apiKey,
                 appId,
                 cb = std::move(onSelected)]() mutable {
        int serverFd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (serverFd < 0) {
            if (cb) cb({});
            return;
        }

        int opt = 1;
        ::setsockopt(serverFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;

        if (::bind(serverFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            ::close(serverFd);
            if (cb) cb({});
            return;
        }

        socklen_t addrLen = sizeof(addr);
        if (::getsockname(serverFd, reinterpret_cast<sockaddr*>(&addr), &addrLen) < 0) {
            ::close(serverFd);
            if (cb) cb({});
            return;
        }

        const uint16_t port = ntohs(addr.sin_port);
        if (::listen(serverFd, 8) < 0) {
            ::close(serverFd);
            if (cb) cb({});
            return;
        }

        const std::string pickerUrl = "http://127.0.0.1:" + std::to_string(port) + "/";
        const std::string htmlPage = buildPickerHtml(accessToken, apiKey, appId);
        openExternalUrl(pickerUrl);

        std::vector<DriveFolder> selectedFolders;
        bool finished = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);

        while (!finished &&
               gPickerSessionCounter.load() == mySessionId &&
               std::chrono::steady_clock::now() < deadline) {
            pollfd pfd{};
            pfd.fd = serverFd;
            pfd.events = POLLIN;
            int pr = ::poll(&pfd, 1, 250);
            if (pr <= 0) continue;

            sockaddr_in clientAddr{};
            socklen_t clientLen = sizeof(clientAddr);
            int clientFd = ::accept(serverFd,
                                    reinterpret_cast<sockaddr*>(&clientAddr),
                                    &clientLen);
            if (clientFd < 0) continue;

            std::string rawReq;
            char chunk[4096];
            size_t headerEnd = std::string::npos;

            // Read until end of HTTP headers
            while (headerEnd == std::string::npos && rawReq.size() < 65536) {
                ssize_t n = ::recv(clientFd, chunk, sizeof(chunk), 0);
                if (n <= 0) break;
                rawReq.append(chunk, static_cast<size_t>(n));
                headerEnd = rawReq.find("\r\n\r\n");
            }

            if (headerEnd == std::string::npos) {
                ::close(clientFd);
                continue;
            }

            std::string headers = rawReq.substr(0, headerEnd);
            std::string body = rawReq.substr(headerEnd + 4);
            size_t contentLength = parseContentLength(headers);

            while (body.size() < contentLength && body.size() < 1048576) {
                ssize_t n = ::recv(clientFd, chunk, sizeof(chunk), 0);
                if (n <= 0) break;
                body.append(chunk, static_cast<size_t>(n));
            }
            if (body.size() > contentLength && contentLength > 0) {
                body.resize(contentLength);
            }

            size_t lineEnd = headers.find("\r\n");
            std::string firstLine =
                lineEnd == std::string::npos ? headers : headers.substr(0, lineEnd);

            if (firstLine.rfind("GET /favicon.ico", 0) == 0) {
                sendResponse(clientFd, 204, "No Content", "text/plain", "");
                ::close(clientFd);
                continue;
            }

            if (firstLine.rfind("GET /", 0) == 0) {
                sendResponse(clientFd, 200, "OK", "text/html; charset=utf-8", htmlPage);
                ::close(clientFd);
                continue;
            }

            if (firstLine.rfind("POST /callback", 0) == 0) {
                try {
                    auto j = nlohmann::json::parse(body);
                    std::string action = j.value("action", "");
                    if (action == "picked" && j.contains("folders") &&
                        j["folders"].is_array()) {
                        for (const auto& f : j["folders"]) {
                            std::string fid = f.value("id", "");
                            std::string fname = f.value("name", "Folder");
                            if (!fid.empty()) {
                                selectedFolders.push_back(DriveFolder{
                                    .id = fid,
                                    .name = fname,
                                });
                            }
                        }
                    }
                } catch (...) {
                }

                sendResponse(clientFd, 200, "OK", "application/json", "{\"ok\":true}");
                ::close(clientFd);
                finished = true;
                break;
            }

            sendResponse(clientFd, 404, "Not Found", "text/plain", "Not Found");
            ::close(clientFd);
        }

        ::close(serverFd);

        if (gPickerSessionCounter.load() == mySessionId) {
            bringAppToFront();
            if (cb) {
                cb(std::move(selectedFolders));
            }
        }
    }).detach();
}

} // namespace mmc::platform
