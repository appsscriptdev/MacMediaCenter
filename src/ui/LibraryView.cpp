#include "LibraryView.hpp"
#include "../platform/KeychainBridge.hpp"

#include <SDL.h>

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <set>

namespace mmc::ui {

namespace {

void copyToBuf(char* dst, size_t dstSize, const std::string& src) {
    if (dstSize == 0) return;
    std::snprintf(dst, dstSize, "%s", src.c_str());
}

std::string formatTimestamp(int64_t ts) {
    if (ts <= 0) return "Never";
    std::time_t t = static_cast<std::time_t>(ts);
    std::tm tmBuf{};
    localtime_r(&t, &tmBuf);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmBuf);
    return std::string(buf);
}

const char* familyLabel(input::ControllerFamily fam) {
    switch (fam) {
        case input::ControllerFamily::Xbox: return "Xbox";
        case input::ControllerFamily::NintendoSwitch: return "Switch";
        case input::ControllerFamily::PlayStation: return "PlayStation";
        case input::ControllerFamily::Generic: return "Gamepad";
        default: return "";
    }
}

} // namespace

LibraryView::LibraryView(auth::OAuthPKCE& oauth,
                         library::LibraryDatabase& db,
                         drive::DriveClient& drive,
                         torrent::TorrentManager& torrents,
                         platform::MetalRenderer& renderer,
                         const UiFonts& fonts,
                         AppCredentials initialCreds,
                         LibraryCallbacks callbacks)
    : oauth_(oauth),
      db_(db),
      drive_(drive),
      torrents_(torrents),
      renderer_(renderer),
      fonts_(fonts),
      callbacks_(std::move(callbacks)) {
    updateCredentials(initialCreds);
}

void LibraryView::updateCredentials(const AppCredentials& creds) {
    copyToBuf(clientIdBuf_, sizeof(clientIdBuf_), creds.googleClientId);
    copyToBuf(clientSecretBuf_, sizeof(clientSecretBuf_), creds.googleClientSecret);
    copyToBuf(pickerKeyBuf_, sizeof(pickerKeyBuf_), creds.googlePickerApiKey);
    copyToBuf(tmdbKeyBuf_, sizeof(tmdbKeyBuf_), creds.tmdbApiKey);
}

void LibraryView::markDirty() {
    dirty_ = true;
}

void LibraryView::setStatusBanner(const std::string& msg, bool isError) {
    statusBanner_ = msg;
    statusIsError_ = isError;
}

bool LibraryView::matchesFilter(const std::string& text, const std::string& query) {
    if (query.empty()) return true;
    auto it = std::search(
        text.begin(), text.end(), query.begin(), query.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != text.end();
}

std::string LibraryView::formatDuration(double seconds) {
    if (seconds <= 0.0) return "";
    int total = static_cast<int>(seconds);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    if (h > 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%dh %02dm", h, m);
        return std::string(buf);
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%dm", std::max(1, m));
    return std::string(buf);
}

void LibraryView::refreshCacheIfNeeded() {
    auto crawl = drive_.status();
    if (crawl.isCrawling && crawl.videosFound != lastCrawlVideosFound_) {
        lastCrawlVideosFound_ = crawl.videosFound;
        dirty_ = true;
    }
    if (wasCrawling_ && !crawl.isCrawling) {
        lastCrawlVideosFound_ = crawl.videosFound;
        dirty_ = true;
        if (!crawl.lastError.empty()) {
            setStatusBanner(crawl.lastError, true);
        } else {
            setStatusBanner(
                "Sync complete: " + std::to_string(crawl.foldersScanned) +
                    " folder(s), " + std::to_string(crawl.videosFound) + " video(s).",
                false);
        }
    }
    wasCrawling_ = crawl.isCrawling;

    if (!dirty_) return;
    dirty_ = false;

    continueWatching_ = db_.getContinueWatching(16);
    movies_ = db_.getMovies();
    shows_ = db_.getTvShows();
    folders_ = db_.getAuthorizedFolders();
    if (selectedShow_.has_value()) {
        selectedShowEpisodes_ =
            db_.getEpisodesForShow(selectedShow_->tmdbId, selectedShow_->title);
    }
}

void LibraryView::render(const input::GamepadFrameActions& gamepad,
                         const input::GamepadManager& gamepadMgr,
                         bool isFullscreen) {
    refreshCacheIfNeeded();

    // Gamepad global library shortcuts
    if (gamepad.tabPrev) {
        int t = (static_cast<int>(activeTab_) + 5) % 6;
        activeTab_ = static_cast<Tab>(t);
        selectedShow_.reset();
    } else if (gamepad.tabNext) {
        int t = (static_cast<int>(activeTab_) + 1) % 6;
        activeTab_ = static_cast<Tab>(t);
        selectedShow_.reset();
    } else if (gamepad.back && activeTab_ == Tab::TvShows && selectedShow_.has_value()) {
        selectedShow_.reset();
    } else if (gamepad.openMenu) {
        activeTab_ = Tab::Settings;
        selectedShow_.reset();
    } else if (gamepad.tertiaryAction && oauth_.isAuthenticated() &&
               !drive_.status().isCrawling) {
        drive_.startSyncAll([this]() { markDirty(); });
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.039f, 0.043f, 0.059f, 1.0f));
    ImGui::Begin("##MMCCinemaShell", nullptr, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    renderTopBar(gamepadMgr, isFullscreen);

    // Main scrollable body
    ImGui::BeginChild("##CinemaScrollBody", ImVec2(0, 0), false);
    if (std::abs(gamepad.rightStickY) > 0.0f) {
        ImGui::SetScrollY(ImGui::GetScrollY() +
                          gamepad.rightStickY * ImGui::GetIO().DeltaTime * 750.0f);
    }

    switch (activeTab_) {
        case Tab::Home:
            renderHome();
            break;
        case Tab::Movies:
            renderMovies();
            break;
        case Tab::TvShows:
            if (selectedShow_.has_value()) {
                renderShowEpisodes(*selectedShow_);
            } else {
                renderTvShows();
            }
            break;
        case Tab::Downloads:
            renderDownloads();
            break;
        case Tab::Folders:
            renderFolders();
            break;
        case Tab::Settings:
            renderSettings(gamepadMgr);
            break;
    }

    ImGui::EndChild();
    ImGui::End();
}

void LibraryView::renderTopBar(const input::GamepadManager& gamepadMgr,
                               bool isFullscreen) {
    const float barH = 72.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.05f, 0.055f, 0.075f, 0.98f));
    ImGui::BeginChild("##TopNavBar", ImVec2(0, barH), false,
                      ImGuiWindowFlags_NoScrollbar);

    ImGui::SetCursorPos(ImVec2(28, 18));
    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::TextColored(ImVec4(0.90f, 0.07f, 0.14f, 1.0f), "MAC");
    ImGui::SameLine(0, 6);
    ImGui::Text("MEDIA CENTER");
    if (fonts_.title) ImGui::PopFont();

    ImGui::SameLine(0, 26);

    auto navBtn = [&](const char* label, Tab tab) {
        bool selected = (activeTab_ == tab);
        ImGui::PushStyleColor(
            ImGuiCol_Button,
            selected ? ImVec4(0.90f, 0.07f, 0.14f, 0.92f) : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(
            ImGuiCol_ButtonHovered,
            selected ? ImVec4(0.96f, 0.14f, 0.20f, 1.0f)
                     : ImVec4(1.0f, 1.0f, 1.0f, 0.10f));
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            selected ? ImVec4(1, 1, 1, 1) : ImVec4(0.75f, 0.78f, 0.84f, 1.0f));
        if (ImGui::Button(label, ImVec2(0, 38))) {
            activeTab_ = tab;
            if (tab != Tab::TvShows) selectedShow_.reset();
        }
        ImGui::PopStyleColor(3);
        ImGui::SameLine(0, 8);
    };

    navBtn("Home", Tab::Home);
    navBtn("Movies", Tab::Movies);
    navBtn("TV Shows", Tab::TvShows);
    int activeTorrents = torrents_.activeCount();
    std::string dlLabel =
        activeTorrents > 0 ? ("Downloads (" + std::to_string(activeTorrents) + ")")
                           : "Downloads";
    navBtn(dlLabel.c_str(), Tab::Downloads);
    navBtn("Folders", Tab::Folders);
    navBtn("Settings", Tab::Settings);

    // Right-aligned status & controls
    float barW = ImGui::GetWindowWidth();
    float rightX = barW - 560.0f;
    if (rightX > ImGui::GetCursorPosX() + 16.0f) {
        ImGui::SetCursorPosX(rightX);
    }

    ImGui::SetNextItemWidth(190);
    ImGui::InputTextWithHint("##SearchTop", "Search titles...",
                             searchBuf_, sizeof(searchBuf_));
    ImGui::SameLine(0, 10);

    if (gamepadMgr.hasController()) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.34f, 0.22f, 0.9f));
        std::string padLabel =
            std::string("BT: ") + familyLabel(gamepadMgr.primaryFamily());
        ImGui::Button(padLabel.c_str(), ImVec2(0, 34));
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 8);
    }

    auto crawl = drive_.status();
    if (crawl.isCrawling) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.35f, 0.65f, 0.9f));
        std::string syncLbl =
            "Syncing: " + std::to_string(crawl.foldersScanned) + "f / " +
            std::to_string(crawl.videosFound) + "v";
        if (ImGui::Button(syncLbl.c_str(), ImVec2(0, 34))) {
            drive_.cancelSync();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 8);
    }

    if (ImGui::Button("Setup", ImVec2(74, 34))) {
        if (callbacks_.onOpenSetupWizard) callbacks_.onOpenSetupWizard();
    }
    ImGui::SameLine(0, 8);

    if (ImGui::Button(isFullscreen ? "Window" : "Fullscreen", ImVec2(96, 34))) {
        if (callbacks_.onToggleFullscreen) callbacks_.onToggleFullscreen();
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();

    if (!statusBanner_.empty()) {
        ImGui::SetCursorPosX(36);
        ImVec4 col = statusIsError_ ? ImVec4(1.0f, 0.42f, 0.42f, 1.0f)
                                    : ImVec4(0.38f, 0.88f, 0.56f, 1.0f);
        ImGui::TextColored(col, "%s", statusBanner_.c_str());
    }
}

void LibraryView::renderHeroBillboard(const HeroTarget& target, float availW) {
    const float heroH = std::clamp(ImGui::GetMainViewport()->WorkSize.y * 0.54f,
                                   440.0f, 620.0f);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + availW, p0.y + heroH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Base obsidian-crimson cinema gradient
    dl->AddRectFilledMultiColor(p0, p1,
                                IM_COL32(18, 22, 34, 255),
                                IM_COL32(42, 14, 22, 255),
                                IM_COL32(10, 11, 15, 255),
                                IM_COL32(10, 11, 15, 255));

    const std::string& imgPath =
        target.isShow
            ? (!target.show.backdropPath.empty() ? target.show.backdropPath
                                                 : target.show.posterPath)
            : (!target.item.backdropPath.empty() ? target.item.backdropPath
                                                 : target.item.posterPath);

    void* tex = renderer_.getOrLoadPosterTexture(imgPath);
    if (tex) {
        // Draw backdrop filling the right/full hero area
        dl->AddImage(reinterpret_cast<ImTextureID>(tex), p0, p1,
                     ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 225));
    }

    // Left-to-right dark vignette for crisp title readability
    dl->AddRectFilledMultiColor(
        p0, ImVec2(p0.x + availW * 0.72f, p1.y),
        IM_COL32(10, 11, 15, 245),
        IM_COL32(10, 11, 15, 20),
        IM_COL32(10, 11, 15, 40),
        IM_COL32(10, 11, 15, 245));

    // Bottom-to-top fade into #0A0B0F background
    dl->AddRectFilledMultiColor(
        ImVec2(p0.x, p1.y - heroH * 0.55f), p1,
        IM_COL32(10, 11, 15, 0),
        IM_COL32(10, 11, 15, 0),
        IM_COL32(10, 11, 15, 255),
        IM_COL32(10, 11, 15, 255));

    // Reserve hero area and overlay interactive CTA controls
    ImGui::SetCursorScreenPos(ImVec2(p0.x + 56.0f, p0.y + heroH * 0.28f));
    ImGui::BeginGroup();

    const char* badgeText =
        target.isShow ? "SERIES"
                      : (target.item.resumeSec > 10.0 ? "CONTINUE WATCHING"
                                                      : "FEATURED FILM");
    ImGui::TextColored(ImVec4(0.92f, 0.14f, 0.20f, 1.0f), "%s", badgeText);

    const std::string& title = target.isShow ? target.show.title : target.item.title;
    if (fonts_.hero) ImGui::PushFont(fonts_.hero);
    ImGui::PushTextWrapPos(p0.x + availW * 0.58f);
    ImGui::Text("%s", title.c_str());
    ImGui::PopTextWrapPos();
    if (fonts_.hero) ImGui::PopFont();

    // Metadata line
    int yr = target.isShow ? target.show.year : target.item.year;
    std::string meta;
    if (yr > 0) meta += std::to_string(yr);
    if (!target.isShow) {
        std::string dur = formatDuration(target.item.durationSec);
        if (!dur.empty()) {
            if (!meta.empty()) meta += "  •  ";
            meta += dur;
        }
        if (target.item.mediaType == "episode") {
            char epBuf[32];
            std::snprintf(epBuf, sizeof(epBuf), "S%02dE%02d",
                          target.item.season, target.item.episode);
            if (!meta.empty()) meta += "  •  ";
            meta += epBuf;
        }
        if (!target.item.subtitleFileId.empty()) {
            if (!meta.empty()) meta += "  •  ";
            meta += "CC";
        }
    }
    if (!meta.empty()) meta += "  •  ";
    meta += "VideoToolbox";
    ImGui::TextColored(ImVec4(0.78f, 0.80f, 0.86f, 1.0f), "%s", meta.c_str());

    const std::string& overview =
        target.isShow ? target.show.overview : target.item.overview;
    if (!overview.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(p0.x + std::min(640.0f, availW * 0.52f));
        ImGui::TextColored(ImVec4(0.84f, 0.86f, 0.90f, 0.92f),
                           "%s", overview.c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Spacing();
    ImGui::Spacing();

    if (target.isShow) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.95f, 0.96f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.07f, 1.0f));
        if (ImGui::Button("Browse Episodes", ImVec2(210, 50))) {
            selectedShow_ = target.show;
            selectedShowEpisodes_ =
                db_.getEpisodesForShow(target.show.tmdbId, target.show.title);
            selectedSeason_ = -1;
            activeTab_ = Tab::TvShows;
        }
        ImGui::PopStyleColor(3);
    } else {
        std::string playLbl =
            target.item.resumeSec > 10.0 ? "Resume" : "Play";
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.95f, 0.96f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.07f, 1.0f));
        if (ImGui::Button(playLbl.c_str(), ImVec2(170, 50))) {
            if (callbacks_.onPlayMedia) callbacks_.onPlayMedia(target.item);
        }
        ImGui::PopStyleColor(3);
    }

    ImGui::EndGroup();
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
    ImGui::Dummy(ImVec2(availW, 12.0f));
}

bool LibraryView::drawLandscapeCard(const library::MediaItem& item,
                                    float cardW,
                                    float cardH,
                                    bool* outFocused) {
    ImGui::PushID(item.fileId.c_str());
    bool clicked = false;

    ImGui::BeginGroup();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + cardW, p0.y + cardH);

    if (ImGui::InvisibleButton("##lcard", ImVec2(cardW, cardH))) {
        clicked = true;
    }
    bool active = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    if (outFocused) *outFocused = active;

    float& anim = hoverAnim_[item.fileId];
    float targetAnim = active ? 1.0f : 0.0f;
    anim += (targetAnim - anim) * std::min(1.0f, ImGui::GetIO().DeltaTime * 12.0f);

    float expand = anim * 6.0f;
    ImVec2 dp0(p0.x - expand, p0.y - expand);
    ImVec2 dp1(p1.x + expand, p1.y + expand);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(dp0, dp1, IM_COL32(22, 25, 32, 255), 10.0f);

    const std::string& imgPath =
        !item.backdropPath.empty() ? item.backdropPath : item.posterPath;
    void* tex = renderer_.getOrLoadPosterTexture(imgPath);
    if (tex) {
        dl->AddImageRounded(reinterpret_cast<ImTextureID>(tex), dp0, dp1,
                            ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 10.0f);
    }

    // Bottom dark gradient + title overlay
    dl->AddRectFilledMultiColor(
        ImVec2(dp0.x, dp1.y - cardH * 0.55f), dp1,
        IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0),
        IM_COL32(8, 9, 12, 235), IM_COL32(8, 9, 12, 235));

    std::string label = item.title;
    if (item.mediaType == "episode") {
        char buf[32];
        std::snprintf(buf, sizeof(buf), " • S%02dE%02d", item.season, item.episode);
        label += buf;
    }
    dl->AddText(ImVec2(dp0.x + 12, dp1.y - 34), IM_COL32(245, 246, 250, 255),
                label.c_str());

    if (item.resumeSec > 5.0 && item.durationSec > 0.0) {
        float frac = static_cast<float>(
            std::clamp(item.resumeSec / item.durationSec, 0.0, 1.0));
        dl->AddRectFilled(ImVec2(dp0.x + 10, dp1.y - 10),
                          ImVec2(dp1.x - 10, dp1.y - 5),
                          IM_COL32(255, 255, 255, 65), 2.0f);
        dl->AddRectFilled(ImVec2(dp0.x + 10, dp1.y - 10),
                          ImVec2(dp0.x + 10 + (dp1.x - dp0.x - 20) * frac,
                                 dp1.y - 5),
                          IM_COL32(229, 9, 20, 255), 2.0f);
    }

    if (active) {
        dl->AddRect(dp0, dp1, IM_COL32(255, 255, 255, 240), 10.0f, 0, 3.0f);
    }

    ImGui::EndGroup();
    ImGui::PopID();
    return clicked;
}

bool LibraryView::drawPosterCard(const std::string& uniqueId,
                                 const std::string& title,
                                 int year,
                                 const std::string& posterPath,
                                 double resumeSec,
                                 double durationSec,
                                 float cardW,
                                 float cardH,
                                 bool* outFocused) {
    ImGui::PushID(uniqueId.c_str());
    bool clicked = false;

    ImGui::BeginGroup();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + cardW, p0.y + cardH);

    if (ImGui::InvisibleButton("##pcard", ImVec2(cardW, cardH))) {
        clicked = true;
    }
    bool active = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    if (outFocused) *outFocused = active;

    float& anim = hoverAnim_[uniqueId];
    float targetAnim = active ? 1.0f : 0.0f;
    anim += (targetAnim - anim) * std::min(1.0f, ImGui::GetIO().DeltaTime * 12.0f);

    float expand = anim * 6.0f;
    ImVec2 dp0(p0.x - expand, p0.y - expand);
    ImVec2 dp1(p1.x + expand, p1.y + expand);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(dp0, dp1, IM_COL32(24, 28, 36, 255), 10.0f);

    void* tex = renderer_.getOrLoadPosterTexture(posterPath);
    if (tex) {
        dl->AddImageRounded(reinterpret_cast<ImTextureID>(tex), dp0, dp1,
                            ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 10.0f);
    } else {
        dl->AddText(ImVec2(dp0.x + 14, dp0.y + cardH * 0.42f),
                    IM_COL32(180, 188, 204, 255), title.c_str());
    }

    if (resumeSec > 5.0 && durationSec > 0.0) {
        float frac = static_cast<float>(std::clamp(resumeSec / durationSec, 0.0, 1.0));
        dl->AddRectFilled(ImVec2(dp0.x, dp1.y - 6.0f), dp1, IM_COL32(0, 0, 0, 190));
        dl->AddRectFilled(ImVec2(dp0.x, dp1.y - 6.0f),
                          ImVec2(dp0.x + (dp1.x - dp0.x) * frac, dp1.y),
                          IM_COL32(229, 9, 20, 255));
    }

    if (active) {
        dl->AddRect(dp0, dp1, IM_COL32(255, 255, 255, 240), 10.0f, 0, 3.0f);
    }

    ImGui::Spacing();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cardW);
    ImGui::Text("%s", title.c_str());
    if (year > 0) {
        ImGui::TextDisabled("%d", year);
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();

    ImGui::PopID();
    return clicked;
}

void LibraryView::renderHome() {
    std::string query(searchBuf_);
    float availW = ImGui::GetContentRegionAvail().x;

    if (movies_.empty() && shows_.empty() && continueWatching_.empty()) {
        ImGui::SetCursorPos(ImVec2(56, 80));
        ImGui::BeginGroup();
        if (fonts_.hero) ImGui::PushFont(fonts_.hero);
        ImGui::Text("Welcome to Mac Media Center");
        if (fonts_.hero) ImGui::PopFont();
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.75f, 0.78f, 0.85f, 1.0f),
                           "Your personal zero-backend Google Drive cinema.");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.90f, 0.07f, 0.14f, 1.0f));
        if (ImGui::Button("Launch Guided Google Drive Setup", ImVec2(320, 48))) {
            if (callbacks_.onOpenSetupWizard) callbacks_.onOpenSetupWizard();
        }
        ImGui::PopStyleColor();
        ImGui::EndGroup();
        return;
    }

    // Default hero target if nothing hovered/focused
    HeroTarget defaultHero;
    if (!continueWatching_.empty()) {
        defaultHero.isShow = false;
        defaultHero.item = continueWatching_.front();
    } else if (!movies_.empty()) {
        defaultHero.isShow = false;
        defaultHero.item = movies_.front();
    } else if (!shows_.empty()) {
        defaultHero.isShow = true;
        defaultHero.show = shows_.front();
    }

    renderHeroBillboard(spotlightTarget_.value_or(defaultHero), availW);

    // Swimlanes with horizontal padding
    ImGui::SetCursorPosX(48.0f);
    ImGui::BeginGroup();
    const float laneW = availW - 96.0f;

    if (!continueWatching_.empty()) {
        if (fonts_.title) ImGui::PushFont(fonts_.title);
        ImGui::Text("Continue Watching");
        if (fonts_.title) ImGui::PopFont();
        ImGui::Spacing();

        ImGui::BeginChild("##LaneContinue", ImVec2(laneW, 218.0f), false,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::SetCursorPos(ImVec2(8, 10));
        for (const auto& item : continueWatching_) {
            if (!matchesFilter(item.title, query)) continue;
            bool focused = false;
            if (drawLandscapeCard(item, 340.0f, 192.0f, &focused)) {
                if (callbacks_.onPlayMedia) callbacks_.onPlayMedia(item);
            }
            if (focused) {
                spotlightTarget_ = HeroTarget{false, item, {}};
            }
            ImGui::SameLine(0, 18.0f);
        }
        ImGui::EndChild();
        ImGui::Spacing();
    }

    if (!movies_.empty()) {
        if (fonts_.title) ImGui::PushFont(fonts_.title);
        ImGui::Text("Movies");
        if (fonts_.title) ImGui::PopFont();
        ImGui::Spacing();

        ImGui::BeginChild("##LaneMovies", ImVec2(laneW, 385.0f), false,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::SetCursorPos(ImVec2(8, 10));
        for (const auto& m : movies_) {
            if (!matchesFilter(m.title, query)) continue;
            bool focused = false;
            if (drawPosterCard("mv_" + m.fileId, m.title, m.year, m.posterPath,
                               m.resumeSec, m.durationSec, 205.0f, 308.0f, &focused)) {
                if (callbacks_.onPlayMedia) callbacks_.onPlayMedia(m);
            }
            if (focused) {
                spotlightTarget_ = HeroTarget{false, m, {}};
            }
            ImGui::SameLine(0, 20.0f);
        }
        ImGui::EndChild();
        ImGui::Spacing();
    }

    if (!shows_.empty()) {
        if (fonts_.title) ImGui::PushFont(fonts_.title);
        ImGui::Text("TV Shows");
        if (fonts_.title) ImGui::PopFont();
        ImGui::Spacing();

        ImGui::BeginChild("##LaneShows", ImVec2(laneW, 385.0f), false,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::SetCursorPos(ImVec2(8, 10));
        for (const auto& s : shows_) {
            if (!matchesFilter(s.title, query)) continue;
            bool focused = false;
            std::string uid = "tv_" + std::to_string(s.tmdbId) + "_" + s.title;
            if (drawPosterCard(uid, s.title, s.year, s.posterPath, 0.0, 0.0,
                               205.0f, 308.0f, &focused)) {
                selectedShow_ = s;
                selectedShowEpisodes_ = db_.getEpisodesForShow(s.tmdbId, s.title);
                selectedSeason_ = -1;
                activeTab_ = Tab::TvShows;
            }
            if (focused) {
                spotlightTarget_ = HeroTarget{true, {}, s};
            }
            ImGui::SameLine(0, 20.0f);
        }
        ImGui::EndChild();
    }

    ImGui::Dummy(ImVec2(1, 32));
    ImGui::EndGroup();
}


void LibraryView::renderMovies() {
    std::string query(searchBuf_);
    ImGui::SetCursorPos(ImVec2(48, 24));
    ImGui::BeginGroup();

    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("All Movies (%zu)", movies_.size());
    if (fonts_.title) ImGui::PopFont();
    ImGui::Spacing();

    if (movies_.empty()) {
        ImGui::TextDisabled("No movies indexed yet.");
        ImGui::EndGroup();
        return;
    }

    const float cardW = 210.0f;
    const float cardH = 315.0f;
    const float spacing = 24.0f;
    float availW = ImGui::GetContentRegionAvail().x - 48.0f;
    int cols = std::max(1, static_cast<int>((availW + spacing) / (cardW + spacing)));

    int col = 0;
    for (const auto& m : movies_) {
        if (!matchesFilter(m.title, query) && !matchesFilter(m.filename, query)) {
            continue;
        }
        if (col > 0) ImGui::SameLine(0, spacing);
        if (drawPosterCard("grid_mv_" + m.fileId, m.title, m.year, m.posterPath,
                           m.resumeSec, m.durationSec, cardW, cardH, nullptr)) {
            if (callbacks_.onPlayMedia) callbacks_.onPlayMedia(m);
        }
        if (++col >= cols) col = 0;
    }

    ImGui::Dummy(ImVec2(1, 32));
    ImGui::EndGroup();
}


void LibraryView::renderTvShows() {
    std::string query(searchBuf_);
    ImGui::SetCursorPos(ImVec2(48, 24));
    ImGui::BeginGroup();

    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("TV Shows (%zu)", shows_.size());
    if (fonts_.title) ImGui::PopFont();
    ImGui::Spacing();

    if (shows_.empty()) {
        ImGui::TextDisabled("No TV shows indexed yet.");
        ImGui::EndGroup();
        return;
    }

    const float cardW = 210.0f;
    const float cardH = 315.0f;
    const float spacing = 24.0f;
    float availW = ImGui::GetContentRegionAvail().x - 48.0f;
    int cols = std::max(1, static_cast<int>((availW + spacing) / (cardW + spacing)));

    int col = 0;
    for (const auto& s : shows_) {
        if (!matchesFilter(s.title, query)) continue;
        if (col > 0) ImGui::SameLine(0, spacing);
        std::string uid = "grid_tv_" + std::to_string(s.tmdbId) + "_" + s.title;
        if (drawPosterCard(uid, s.title, s.year, s.posterPath, 0.0, 0.0,
                           cardW, cardH, nullptr)) {
            selectedShow_ = s;
            selectedShowEpisodes_ = db_.getEpisodesForShow(s.tmdbId, s.title);
            selectedSeason_ = -1;
        }
        if (++col >= cols) col = 0;
    }

    ImGui::Dummy(ImVec2(1, 32));
    ImGui::EndGroup();
}


void LibraryView::renderShowEpisodes(const library::TvShow& show) {
    float availW = ImGui::GetContentRegionAvail().x;
    const float bannerH = 340.0f;
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + availW, p0.y + bannerH);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilledMultiColor(p0, p1,
                                IM_COL32(20, 24, 36, 255),
                                IM_COL32(45, 16, 24, 255),
                                IM_COL32(10, 11, 15, 255),
                                IM_COL32(10, 11, 15, 255));

    const std::string& img =
        !show.backdropPath.empty() ? show.backdropPath : show.posterPath;
    void* tex = renderer_.getOrLoadPosterTexture(img);
    if (tex) {
        dl->AddImage(reinterpret_cast<ImTextureID>(tex), p0, p1,
                     ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 200));
    }
    dl->AddRectFilledMultiColor(
        p0, p1,
        IM_COL32(10, 11, 15, 220),
        IM_COL32(10, 11, 15, 80),
        IM_COL32(10, 11, 15, 255),
        IM_COL32(10, 11, 15, 255));

    ImGui::SetCursorScreenPos(ImVec2(p0.x + 48, p0.y + 32));
    ImGui::BeginGroup();
    if (ImGui::Button("<- Back to TV Shows", ImVec2(190, 38))) {
        selectedShow_.reset();
        ImGui::EndGroup();
        return;
    }
    ImGui::Spacing();
    if (fonts_.hero) ImGui::PushFont(fonts_.hero);
    ImGui::Text("%s", show.title.c_str());
    if (fonts_.hero) ImGui::PopFont();
    if (show.year > 0) {
        ImGui::TextColored(ImVec4(0.78f, 0.80f, 0.86f, 1.0f), "%d", show.year);
    }
    if (!show.overview.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(p0.x + std::min(700.0f, availW - 96.0f));
        ImGui::TextColored(ImVec4(0.84f, 0.86f, 0.90f, 0.92f),
                           "%s", show.overview.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndGroup();

    ImGui::SetCursorScreenPos(ImVec2(p0.x + 48, p1.y + 16));
    ImGui::BeginGroup();

    // Collect distinct seasons
    std::set<int> seasons;
    for (const auto& ep : selectedShowEpisodes_) {
        seasons.insert(ep.season);
    }
    if (!seasons.empty()) {
        if (selectedSeason_ == -1 || !seasons.contains(selectedSeason_)) {
            selectedSeason_ = *seasons.begin();
        }
        for (int s : seasons) {
            bool active = (s == selectedSeason_);
            ImGui::PushStyleColor(
                ImGuiCol_Button,
                active ? ImVec4(0.90f, 0.07f, 0.14f, 1.0f)
                       : ImVec4(0.16f, 0.18f, 0.23f, 0.9f));
            std::string lbl = "Season " + std::to_string(s);
            if (ImGui::Button(lbl.c_str(), ImVec2(120, 38))) {
                selectedSeason_ = s;
            }
            ImGui::PopStyleColor();
            ImGui::SameLine(0, 10);
        }
        ImGui::NewLine();
        ImGui::Spacing();
    }

    for (const auto& ep : selectedShowEpisodes_) {
        if (selectedSeason_ != -1 && ep.season != selectedSeason_) continue;
        ImGui::PushID(ep.fileId.c_str());

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.14f, 0.18f, 0.92f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.23f, 0.30f, 1.0f));
        std::string rowText =
            "  S" + std::to_string(ep.season) + "E" + std::to_string(ep.episode) +
            "   |   " + ep.filename;
        std::string dur = formatDuration(ep.durationSec);
        if (!dur.empty()) rowText += "   (" + dur + ")";
        if (!ep.subtitleFileId.empty()) rowText += "   [CC]";

        if (ImGui::Button(rowText.c_str(), ImVec2(availW - 96.0f, 58.0f))) {
            if (callbacks_.onPlayMedia) callbacks_.onPlayMedia(ep);
        }
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    }

    ImGui::Dummy(ImVec2(1, 32));
    ImGui::EndGroup();
}


void LibraryView::renderFolders() {
    ImGui::SetCursorPos(ImVec2(56, 32));
    ImGui::BeginGroup();

    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Authorized Google Drive Folders");
    if (fonts_.title) ImGui::PopFont();

    ImGui::TextDisabled(
        "Uses read-only Google Drive access (drive.readonly) to recursively scan all subfolders.");
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.90f, 0.07f, 0.14f, 1.0f));
    if (ImGui::Button("Add Folder via Google Picker", ImVec2(260, 44))) {
        if (callbacks_.onAddDriveFolder) callbacks_.onAddDriveFolder();
    }
    ImGui::PopStyleColor();
    ImGui::SameLine(0, 12);
    if (ImGui::Button("Re-Sync All Folders", ImVec2(200, 44))) {
        drive_.startSyncAll([this]() { markDirty(); });
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (folders_.empty()) {
        ImGui::TextDisabled("No folders authorized yet.");
        ImGui::EndGroup();
        return;
    }

    for (const auto& f : folders_) {
        ImGui::PushID(f.folderId.c_str());
        ImGui::Text("%s", f.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)  Last synced: %s",
                            f.folderId.c_str(),
                            formatTimestamp(f.lastSyncedAt).c_str());
        ImGui::SameLine();
        if (ImGui::Button("Sync", ImVec2(80, 32))) {
            drive_.startSyncFolder(f.folderId, [this]() { markDirty(); });
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove", ImVec2(90, 32))) {
            db_.removeAuthorizedFolder(f.folderId);
            markDirty();
        }
        ImGui::PopID();
    }

    ImGui::EndGroup();
}

void LibraryView::renderDownloads() {
    ImGui::SetCursorPos(ImVec2(56, 32));
    ImGui::BeginGroup();

    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Transfers -> Google Drive");
    if (fonts_.title) ImGui::PopFont();
    ImGui::TextDisabled(
        "Stages personal, authorized, or Creative Commons media locally, organizes into Movies/<Title> (<Year>) or TV Shows/<Show>/Season XX, uploads to Drive, and clears local storage.");
    ImGui::Spacing();

    if (folders_.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.32f, 1.0f),
                           "Authorize at least one Google Drive folder before adding torrents.");
        if (ImGui::Button("Add Drive Folder", ImVec2(200, 40))) {
            if (callbacks_.onAddDriveFolder) callbacks_.onAddDriveFolder();
        }
        ImGui::EndGroup();
        return;
    }

    if (selectedTargetFolderIdx_ < 0 ||
        selectedTargetFolderIdx_ >= static_cast<int>(folders_.size())) {
        selectedTargetFolderIdx_ = 0;
    }

    // Target Drive Root Folder selector
    ImGui::SetNextItemWidth(300);
    if (ImGui::BeginCombo("Destination Drive Root",
                          folders_[selectedTargetFolderIdx_].name.c_str())) {
        for (int i = 0; i < static_cast<int>(folders_.size()); ++i) {
            bool isSel = (i == selectedTargetFolderIdx_);
            if (ImGui::Selectable(folders_[i].name.c_str(), isSel)) {
                selectedTargetFolderIdx_ = i;
            }
            if (isSel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::Spacing();
    ImGui::SetNextItemWidth(620);
    ImGui::InputTextWithHint("##MagnetUri", "Paste magnet:?xt=urn:btih:... link",
                             magnetBuf_, sizeof(magnetBuf_));
    ImGui::SameLine(0, 10);

    const auto& targetFolder = folders_[selectedTargetFolderIdx_];
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.90f, 0.07f, 0.14f, 1.0f));
    if (ImGui::Button("Add Magnet", ImVec2(140, 38))) {
        std::string err;
        if (torrents_.addMagnet(magnetBuf_, targetFolder.folderId,
                                targetFolder.name, err)) {
            magnetBuf_[0] = '\0';
            setStatusBanner("Torrent added! Downloading & staging...", false);
        } else {
            setStatusBanner(err, true);
        }
    }
    ImGui::PopStyleColor();

    ImGui::SameLine(0, 8);
    if (ImGui::Button("Paste Magnet", ImVec2(130, 38))) {
        char* clip = SDL_GetClipboardText();
        if (clip) {
            copyToBuf(magnetBuf_, sizeof(magnetBuf_), clip);
            SDL_free(clip);
        }
    }
    ImGui::SameLine(0, 8);
    if (ImGui::Button("Open .torrent...", ImVec2(150, 38))) {
        if (auto path = platform::openTorrentFileDialog()) {
            std::string err;
            if (torrents_.addTorrentFile(*path, targetFolder.folderId,
                                         targetFolder.name, err)) {
                setStatusBanner("Started torrent file!", false);
            } else {
                setStatusBanner(err, true);
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    auto jobList = torrents_.jobs();
    if (jobList.empty()) {
        ImGui::TextDisabled("No active or recent torrent transfers.");
        ImGui::EndGroup();
        return;
    }

    if (ImGui::Button("Clear Completed / Cancelled", ImVec2(240, 34))) {
        torrents_.clearFinished();
    }
    ImGui::Spacing();

    auto formatRate = [](int64_t bps) -> std::string {
        if (bps <= 0) return "0 B/s";
        double mb = static_cast<double>(bps) / (1024.0 * 1024.0);
        char buf[32];
        if (mb >= 1.0) {
            std::snprintf(buf, sizeof(buf), "%.1f MB/s", mb);
        } else {
            std::snprintf(buf, sizeof(buf), "%.0f KB/s",
                          static_cast<double>(bps) / 1024.0);
        }
        return std::string(buf);
    };

    float cardW = std::max(600.0f, ImGui::GetContentRegionAvail().x - 56.0f);
    for (const auto& j : jobList) {
        ImGui::PushID(j.id.c_str());
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.13f, 0.96f));
        ImGui::BeginChild("##JobCard", ImVec2(cardW, 118.0f), true);

        ImGui::Text("%s", j.name.c_str());

        const char* stateStr = "Unknown";
        ImVec4 stateCol(0.75f, 0.78f, 0.84f, 1.0f);
        float barVal = 0.0f;
        std::string overlay;

        switch (j.state) {
            case torrent::JobState::FetchingMetadata:
                stateStr = "Fetching Metadata";
                stateCol = ImVec4(1.0f, 0.82f, 0.35f, 1.0f);
                overlay = std::to_string(j.numPeers) + " peers";
                break;
            case torrent::JobState::Downloading:
                stateStr = "Downloading Locally";
                stateCol = ImVec4(0.38f, 0.72f, 1.0f, 1.0f);
                barVal = j.downloadProgress;
                overlay = std::to_string(static_cast<int>(barVal * 100.0f)) + "%  •  " +
                          formatRate(j.downloadRateBps) + "  •  " +
                          std::to_string(j.numPeers) + " peers";
                break;
            case torrent::JobState::Paused:
                stateStr = "Paused";
                barVal = j.downloadProgress;
                overlay = std::to_string(static_cast<int>(barVal * 100.0f)) + "%";
                break;
            case torrent::JobState::Uploading:
                stateStr = "Uploading to Google Drive";
                stateCol = ImVec4(0.35f, 0.88f, 0.56f, 1.0f);
                barVal = j.uploadProgress;
                overlay = std::to_string(static_cast<int>(barVal * 100.0f)) + "%  •  " +
                          formatRate(j.uploadRateBps) +
                          (j.destinationDrivePath.empty()
                               ? ""
                               : ("  ->  " + j.destinationDrivePath));
                break;
            case torrent::JobState::CleaningUp:
                stateStr = "Clearing Local Storage...";
                stateCol = ImVec4(0.35f, 0.88f, 0.56f, 1.0f);
                barVal = 1.0f;
                break;
            case torrent::JobState::Completed:
                stateStr = "Completed & Local Storage Cleared";
                stateCol = ImVec4(0.35f, 0.88f, 0.56f, 1.0f);
                barVal = 1.0f;
                overlay = j.destinationDrivePath;
                break;
            case torrent::JobState::Failed:
                stateStr = "Failed";
                stateCol = ImVec4(1.0f, 0.42f, 0.42f, 1.0f);
                overlay = j.errorMessage;
                break;
            case torrent::JobState::Cancelled:
                stateStr = "Cancelled";
                break;
        }

        ImGui::SameLine(cardW - 310.0f);
        ImGui::TextColored(stateCol, "%s", stateStr);

        ImGui::ProgressBar(barVal, ImVec2(cardW - 360.0f, 24.0f), overlay.c_str());
        ImGui::SameLine(0, 12);

        if (j.state == torrent::JobState::Downloading ||
            j.state == torrent::JobState::FetchingMetadata ||
            j.state == torrent::JobState::Paused) {
            if (ImGui::Button(j.state == torrent::JobState::Paused ? "Resume" : "Pause",
                              ImVec2(90, 28))) {
                torrents_.pauseOrResume(j.id);
            }
            ImGui::SameLine(0, 8);
        } else if (j.state == torrent::JobState::Failed) {
            if (ImGui::Button("Retry Upload", ImVec2(115, 28))) {
                torrents_.retryUpload(j.id);
            }
            ImGui::SameLine(0, 8);
        }

        if (j.state != torrent::JobState::Completed &&
            j.state != torrent::JobState::Cancelled) {
            if (ImGui::Button("Cancel & Delete", ImVec2(130, 28))) {
                torrents_.cancelAndDelete(j.id);
            }
        }

        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }

    ImGui::EndGroup();
}

void LibraryView::renderSettings(const input::GamepadManager& gamepadMgr) {
    ImGui::SetCursorPos(ImVec2(56, 32));
    ImGui::BeginGroup();

    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Settings & Controller Setup");
    if (fonts_.title) ImGui::PopFont();
    ImGui::Spacing();

    if (ImGui::Button("Launch Guided Google Drive Setup", ImVec2(300, 42))) {
        if (callbacks_.onOpenSetupWizard) callbacks_.onOpenSetupWizard();
    }
    ImGui::SameLine(0, 12);
    if (ImGui::Button("Import client_secret.json...", ImVec2(240, 42))) {
        if (auto path = platform::openJsonFileDialog()) {
            std::string cid, csec;
            if (importGoogleOAuthClientJsonFile(*path, cid, csec)) {
                copyToBuf(clientIdBuf_, sizeof(clientIdBuf_), cid);
                copyToBuf(clientSecretBuf_, sizeof(clientSecretBuf_), csec);
                setStatusBanner("Imported OAuth Client JSON. Click Save Settings.", false);
            } else {
                setStatusBanner("Invalid Google OAuth JSON file.", true);
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemWidth(520);
    ImGui::InputText("Google OAuth Client ID", clientIdBuf_, sizeof(clientIdBuf_));
    ImGui::SetNextItemWidth(520);
    ImGui::InputText("Google Client Secret (optional)",
                     clientSecretBuf_, sizeof(clientSecretBuf_),
                     ImGuiInputTextFlags_Password);
    ImGui::SetNextItemWidth(520);
    ImGui::InputText("Google Picker API Key", pickerKeyBuf_, sizeof(pickerKeyBuf_));
    ImGui::SetNextItemWidth(520);
    ImGui::InputText("TMDB API Key (v3)", tmdbKeyBuf_, sizeof(tmdbKeyBuf_),
                     ImGuiInputTextFlags_Password);

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.90f, 0.07f, 0.14f, 1.0f));
    if (ImGui::Button("Save Settings", ImVec2(180, 44))) {
        AppCredentials creds{
            .googleClientId = clientIdBuf_,
            .googleClientSecret = clientSecretBuf_,
            .googlePickerApiKey = pickerKeyBuf_,
            .tmdbApiKey = tmdbKeyBuf_,
        };
        if (callbacks_.onSaveCredentials) callbacks_.onSaveCredentials(creds);
        setStatusBanner("Settings saved to AES-256 encrypted local vault.", false);
    }
    ImGui::PopStyleColor();

    if (oauth_.isAuthenticated()) {
        ImGui::SameLine(0, 12);
        if (ImGui::Button("Sign Out of Google", ImVec2(180, 44))) {
            if (callbacks_.onSignOut) callbacks_.onSignOut();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Bluetooth Controller");
    if (fonts_.title) ImGui::PopFont();

    if (gamepadMgr.hasController()) {
        ImGui::TextColored(ImVec4(0.35f, 0.88f, 0.56f, 1.0f),
                           "Connected: %s (%s)",
                           gamepadMgr.primaryControllerName().c_str(),
                           familyLabel(gamepadMgr.primaryFamily()));
    } else {
        ImGui::TextDisabled(
            "No controller connected. Pair an Xbox 360 / One / Series, "
            "Switch Pro / Joy-Con, or PS4 / PS5 controller via macOS Bluetooth.");
    }
    ImGui::Spacing();
    ImGui::TextDisabled(
        "Library:  D-Pad / Left Stick = Navigate  •  A = Select  •  B = Back  •  "
        "LB/RB = Switch Tabs  •  Right Stick = Scroll");
    ImGui::TextDisabled(
        "Player:   A / Start = Play/Pause  •  D-Pad L/R or LB/RB = ±10s  •  "
        "LT/RT = ±60s  •  D-Pad U/D = Volume  •  Y = Subtitles  •  X = Audio  •  B = Exit");

    ImGui::Dummy(ImVec2(1, 32));
    ImGui::EndGroup();
}

} // namespace mmc::ui
