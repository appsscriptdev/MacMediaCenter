#pragma once

#include <SDL.h>

#include <cstdint>
#include <string>
#include <vector>

namespace mmc::input {

enum class ControllerFamily {
    None,
    Xbox,
    NintendoSwitch,
    PlayStation,
    Generic
};

struct GamepadFrameActions {
    bool confirm = false;          // A / South
    bool back = false;             // B / East
    bool secondaryAction = false;  // X / West (Audio in player)
    bool tertiaryAction = false;   // Y / North (Subtitles in player, Sync in library)
    bool tabPrev = false;          // LB (-10s in player, prev tab in library)
    bool tabNext = false;          // RB (+10s in player, next tab in library)
    bool seekBackLarge = false;    // LT (-60s in player)
    bool seekFwdLarge = false;     // RT (+60s in player)
    bool dpadLeft = false;
    bool dpadRight = false;
    bool dpadUp = false;
    bool dpadDown = false;
    bool togglePlayPause = false;  // Start
    bool toggleFullscreen = false; // Back / Select
    bool openMenu = false;         // Start in library
    float rightStickY = 0.0f;      // [-1, 1] with deadzone
    bool anyActivity = false;
};

class GamepadManager {
public:
    GamepadManager() = default;
    ~GamepadManager();

    GamepadManager(const GamepadManager&) = delete;
    GamepadManager& operator=(const GamepadManager&) = delete;

    void initialize();
    void shutdown();

    void processEvent(const SDL_Event& ev);
    GamepadFrameActions pollFrame(float dt);

    bool hasController() const;
    std::string primaryControllerName() const;
    ControllerFamily primaryFamily() const;
    std::string consumeToast();

    void rumbleTap(uint16_t low = 0x1800, uint16_t high = 0x3000, uint32_t ms = 60);

private:
    struct ConnectedPad {
        SDL_JoystickID instanceId = -1;
        SDL_GameController* handle = nullptr;
        std::string name;
        ControllerFamily family = ControllerFamily::Generic;
    };

    struct RepeatState {
        bool held = false;
        float timer = 0.0f;
        bool initialFired = false;
    };

    void openControllerAtIndex(int deviceIndex);
    void closeControllerByInstanceId(SDL_JoystickID id);
    void syncImGuiGamepads();
    static ControllerFamily classifyController(SDL_GameController* ctrl,
                                                 const std::string& name);
    bool updateRepeat(RepeatState& state, bool isDown, float dt);

    std::vector<ConnectedPad> pads_;
    std::string pendingToast_;

    // Edge-trigger and repeat tracking across frames
    bool prevA_ = false;
    bool prevB_ = false;
    bool prevX_ = false;
    bool prevY_ = false;
    bool prevLB_ = false;
    bool prevRB_ = false;
    bool prevStart_ = false;
    bool prevBack_ = false;
    bool prevLT_ = false;
    bool prevRT_ = false;

    RepeatState repLeft_;
    RepeatState repRight_;
    RepeatState repUp_;
    RepeatState repDown_;
};

} // namespace mmc::input
