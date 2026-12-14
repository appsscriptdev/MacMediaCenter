#include "PlayerOverlay.hpp"

#include <SDL.h>

#include "imgui.h"

#include <algorithm>
#include <cstdio>

namespace mmc::ui {

PlayerOverlay::PlayerOverlay(const UiFonts& fonts, PlayerCallbacks callbacks)
    : fonts_(fonts), callbacks_(std::move(callbacks)) {}

void PlayerOverlay::notifyActivity() {
    lastActivity_ = std::chrono::steady_clock::now();
}

std::string PlayerOverlay::formatTime(double seconds) {
    if (seconds < 0.0) seconds = 0.0;
    int total = static_cast<int>(seconds);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    char buf[32];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, s);
    } else {
        std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    }
    return std::string(buf);
}

void PlayerOverlay::render(player::MpvEngine& mpv,
                           void* videoTexture,
                           int videoTexW,
                           int videoTexH,
                           const input::GamepadFrameActions& gamepad,
                           bool hasGamepad,
                           bool mouseInsideWindow) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 vpPos = vp->WorkPos;
    ImVec2 vpSize = vp->WorkSize;

    // 1. Draw letterboxed/pillarboxed video frame on background draw list
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(vpPos, ImVec2(vpPos.x + vpSize.x, vpPos.y + vpSize.y),
                      IM_COL32(0, 0, 0, 255));

    if (videoTexture && videoTexW > 0 && videoTexH > 0) {
        float vidAspect = static_cast<float>(videoTexW) / static_cast<float>(videoTexH);
        float vpAspect = vpSize.x / std::max(1.0f, vpSize.y);

        float drawW = vpSize.x;
        float drawH = vpSize.y;
        if (vidAspect > vpAspect) {
            drawH = vpSize.x / vidAspect;
        } else {
            drawW = vpSize.y * vidAspect;
        }

        float x0 = vpPos.x + (vpSize.x - drawW) * 0.5f;
        float y0 = vpPos.y + (vpSize.y - drawH) * 0.5f;
        bg->AddImage(reinterpret_cast<ImTextureID>(videoTexture),
                     ImVec2(x0, y0), ImVec2(x0 + drawW, y0 + drawH));
    }

    // 2. Keyboard & Mouse activity
    ImGuiIO& io = ImGui::GetIO();
    bool mouseAtEdge =
        io.MousePos.x <= vpPos.x + 2.0f ||
        io.MousePos.x >= vpPos.x + vpSize.x - 3.0f ||
        io.MousePos.y <= vpPos.y + 2.0f ||
        io.MousePos.y >= vpPos.y + vpSize.y - 3.0f ||
        !ImGui::IsMousePosValid(&io.MousePos);
    bool mouseOffScreen = !mouseInsideWindow || mouseAtEdge;

    if (!mouseOffScreen &&
        (io.MousePos.x != lastMouseX_ || io.MousePos.y != lastMouseY_ ||
         ImGui::IsMouseClicked(0))) {
        lastMouseX_ = io.MousePos.x;
        lastMouseY_ = io.MousePos.y;
        notifyActivity();
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
        mpv.togglePause();
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        mpv.seekRelative(-10.0);
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        mpv.seekRelative(10.0);
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_M)) {
        mpv.toggleMute();
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_S)) {
        mpv.cycleSubtitles();
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_A)) {
        mpv.cycleAudio();
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_F)) {
        if (callbacks_.onToggleFullscreen) callbacks_.onToggleFullscreen();
        notifyActivity();
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        if (callbacks_.onBackToLibrary) callbacks_.onBackToLibrary();
        return;
    }

    // 3. Bluetooth Gamepad playback controls
    if (gamepad.anyActivity) {
        notifyActivity();
    }
    if (gamepad.back) {
        if (callbacks_.onBackToLibrary) callbacks_.onBackToLibrary();
        return;
    }
    if (gamepad.togglePlayPause) {
        mpv.togglePause();
    }
    if (gamepad.dpadLeft || gamepad.tabPrev) {
        mpv.seekRelative(-10.0);
    }
    if (gamepad.dpadRight || gamepad.tabNext) {
        mpv.seekRelative(10.0);
    }
    if (gamepad.seekBackLarge) {
        mpv.seekRelative(-60.0);
    }
    if (gamepad.seekFwdLarge) {
        mpv.seekRelative(60.0);
    }
    if (gamepad.dpadUp) {
        mpv.setVolume(mpv.volume() + 5.0);
    }
    if (gamepad.dpadDown) {
        mpv.setVolume(mpv.volume() - 5.0);
    }
    if (gamepad.tertiaryAction) {
        mpv.cycleSubtitles();
    }
    if (gamepad.secondaryAction) {
        mpv.cycleAudio();
    }
    if (gamepad.toggleFullscreen) {
        if (callbacks_.onToggleFullscreen) callbacks_.onToggleFullscreen();
    }

    auto idleSec = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::steady_clock::now() - lastActivity_)
                       .count();
    bool showHud =
        mpv.isBuffering() || !mpv.lastError().empty() ||
        (!mouseOffScreen && (mpv.isPaused() || idleSec < 3)) ||
        (gamepad.anyActivity);
    SDL_ShowCursor(showHud ? SDL_ENABLE : SDL_DISABLE);
    if (!showHud) {
        return;
    }

    // 4. Cinematic Top & Bottom Gradient Scrims
    ImDrawList* fg = ImGui::GetBackgroundDrawList();
    fg->AddRectFilledMultiColor(
        vpPos, ImVec2(vpPos.x + vpSize.x, vpPos.y + 130.0f),
        IM_COL32(6, 7, 10, 225), IM_COL32(6, 7, 10, 225),
        IM_COL32(6, 7, 10, 0), IM_COL32(6, 7, 10, 0));
    fg->AddRectFilledMultiColor(
        ImVec2(vpPos.x, vpPos.y + vpSize.y - 180.0f),
        ImVec2(vpPos.x + vpSize.x, vpPos.y + vpSize.y),
        IM_COL32(6, 7, 10, 0), IM_COL32(6, 7, 10, 0),
        IM_COL32(6, 7, 10, 240), IM_COL32(6, 7, 10, 240));

    ImGuiWindowFlags hudFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground;

    // Top HUD
    ImGui::SetNextWindowPos(ImVec2(vpPos.x + 36, vpPos.y + 20));
    ImGui::SetNextWindowSize(ImVec2(vpSize.x - 72, 76));
    ImGui::Begin("##PlayerTopHud", nullptr, hudFlags);

    if (ImGui::Button("<- Back", ImVec2(110, 38))) {
        if (callbacks_.onBackToLibrary) callbacks_.onBackToLibrary();
    }
    ImGui::SameLine(0, 20);

    if (mpv.currentItem().has_value()) {
        const auto& item = *mpv.currentItem();
        if (fonts_.title) ImGui::PushFont(fonts_.title);
        if (item.mediaType == "episode") {
            ImGui::Text("%s  •  S%02dE%02d",
                        item.title.c_str(), item.season, item.episode);
        } else {
            ImGui::Text("%s", item.title.c_str());
        }
        if (fonts_.title) ImGui::PopFont();
    }

    ImGui::SameLine(0, 18);
    ImGui::TextColored(ImVec4(0.38f, 0.88f, 0.56f, 1.0f), "VideoToolbox");

    if (mpv.isBuffering()) {
        ImGui::SameLine(0, 18);
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f), "Buffering...");
    }
    if (!mpv.lastError().empty()) {
        ImGui::SameLine(0, 18);
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f),
                           "%s", mpv.lastError().c_str());
    }
    ImGui::End();

    // Bottom HUD
    ImGui::SetNextWindowPos(ImVec2(vpPos.x + 36, vpPos.y + vpSize.y - 134));
    ImGui::SetNextWindowSize(ImVec2(vpSize.x - 72, 120));
    ImGui::Begin("##PlayerBottomHud", nullptr, hudFlags);

    double cur = mpv.currentTime();
    double dur = std::max(mpv.duration(), 1.0);
    float posF = static_cast<float>(cur);
    float durF = static_cast<float>(dur);

    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.90f, 0.07f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(1.0f, 0.2f, 0.25f, 1.0f));
    ImGui::SetNextItemWidth(-1);
    std::string timeOverlay = formatTime(cur) + " / " + formatTime(mpv.duration());
    if (ImGui::SliderFloat("##Seek", &posF, 0.0f, durF, timeOverlay.c_str())) {
        mpv.seekAbsolute(static_cast<double>(posF));
        notifyActivity();
    }
    ImGui::PopStyleColor(2);

    ImGui::Spacing();

    if (ImGui::Button(mpv.isPaused() ? "Play" : "Pause", ImVec2(88, 36))) {
        mpv.togglePause();
        notifyActivity();
    }
    ImGui::SameLine(0, 8);
    if (ImGui::Button("-10s", ImVec2(64, 36))) {
        mpv.seekRelative(-10.0);
        notifyActivity();
    }
    ImGui::SameLine(0, 8);
    if (ImGui::Button("+10s", ImVec2(64, 36))) {
        mpv.seekRelative(10.0);
        notifyActivity();
    }
    ImGui::SameLine(0, 14);
    if (ImGui::Button(mpv.isMuted() ? "Unmute" : "Mute", ImVec2(80, 36))) {
        mpv.toggleMute();
        notifyActivity();
    }
    ImGui::SameLine(0, 8);
    float vol = static_cast<float>(mpv.volume());
    ImGui::SetNextItemWidth(130);
    if (ImGui::SliderFloat("##Vol", &vol, 0.0f, 130.0f, "%.0f%%")) {
        mpv.setVolume(static_cast<double>(vol));
        notifyActivity();
    }
    ImGui::SameLine(0, 14);
    if (ImGui::Button("Audio (A)", ImVec2(96, 36))) {
        mpv.cycleAudio();
        notifyActivity();
    }
    ImGui::SameLine(0, 8);
    if (ImGui::Button("Sub (S)", ImVec2(84, 36))) {
        mpv.cycleSubtitles();
        notifyActivity();
    }
    ImGui::SameLine(0, 8);
    if (ImGui::Button("Fullscreen (F)", ImVec2(128, 36))) {
        if (callbacks_.onToggleFullscreen) callbacks_.onToggleFullscreen();
        notifyActivity();
    }

    if (hasGamepad) {
        ImGui::SameLine(0, 24);
        ImGui::TextDisabled(
            "A: Play/Pause  •  LB/RB: ±10s  •  LT/RT: ±60s  •  Y: Sub  •  X: Audio  •  B: Back");
    }

    ImGui::End();
}

} // namespace mmc::ui
