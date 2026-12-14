#pragma once

#include "../input/GamepadManager.hpp"
#include "../player/MpvEngine.hpp"
#include "UiTheme.hpp"

#include <chrono>
#include <functional>
#include <string>

namespace mmc::ui {

struct PlayerCallbacks {
    std::function<void()> onBackToLibrary;
    std::function<void()> onToggleFullscreen;
};

class PlayerOverlay {
public:
    PlayerOverlay(const UiFonts& fonts, PlayerCallbacks callbacks);

    void notifyActivity();
    void render(player::MpvEngine& mpv,
                void* videoTexture,
                int videoTexW,
                int videoTexH,
                const input::GamepadFrameActions& gamepad,
                bool hasGamepad,
                bool mouseInsideWindow);

private:
    static std::string formatTime(double seconds);

    UiFonts fonts_;
    PlayerCallbacks callbacks_;
    std::chrono::steady_clock::time_point lastActivity_ =
        std::chrono::steady_clock::now();
    float lastMouseX_ = -1.0f;
    float lastMouseY_ = -1.0f;
};

} // namespace mmc::ui
