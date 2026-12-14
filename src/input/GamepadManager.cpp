#include "GamepadManager.hpp"

#include "imgui_impl_sdl2.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace mmc::input {

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

float normalizeAxis(int16_t raw) {
    float v = static_cast<float>(raw) / 32767.0f;
    return std::clamp(v, -1.0f, 1.0f);
}

} // namespace

GamepadManager::~GamepadManager() {
    shutdown();
}

void GamepadManager::initialize() {
    int count = SDL_NumJoysticks();
    for (int i = 0; i < count; ++i) {
        if (SDL_IsGameController(i)) {
            openControllerAtIndex(i);
        }
    }
    syncImGuiGamepads();
}

void GamepadManager::shutdown() {
    for (auto& pad : pads_) {
        if (pad.handle) {
            SDL_GameControllerClose(pad.handle);
            pad.handle = nullptr;
        }
    }
    pads_.clear();
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
}

ControllerFamily GamepadManager::classifyController(SDL_GameController* ctrl,
                                                      const std::string& name) {
    SDL_GameControllerType type = SDL_GameControllerGetType(ctrl);
    switch (type) {
        case SDL_CONTROLLER_TYPE_XBOX360:
        case SDL_CONTROLLER_TYPE_XBOXONE:
            return ControllerFamily::Xbox;
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
            return ControllerFamily::NintendoSwitch;
        case SDL_CONTROLLER_TYPE_PS3:
        case SDL_CONTROLLER_TYPE_PS4:
        case SDL_CONTROLLER_TYPE_PS5:
            return ControllerFamily::PlayStation;
        default:
            break;
    }

    std::string lower = toLower(name);
    if (lower.find("xbox") != std::string::npos ||
        lower.find("xinput") != std::string::npos) {
        return ControllerFamily::Xbox;
    }
    if (lower.find("switch") != std::string::npos ||
        lower.find("nintendo") != std::string::npos ||
        lower.find("joy-con") != std::string::npos ||
        lower.find("pro controller") != std::string::npos) {
        return ControllerFamily::NintendoSwitch;
    }
    if (lower.find("playstation") != std::string::npos ||
        lower.find("dualshock") != std::string::npos ||
        lower.find("dualsense") != std::string::npos) {
        return ControllerFamily::PlayStation;
    }
    return ControllerFamily::Generic;
}

void GamepadManager::openControllerAtIndex(int deviceIndex) {
    SDL_GameController* ctrl = SDL_GameControllerOpen(deviceIndex);
    if (!ctrl) return;

    SDL_Joystick* joy = SDL_GameControllerGetJoystick(ctrl);
    SDL_JoystickID id = joy ? SDL_JoystickInstanceID(joy) : -1;

    for (const auto& existing : pads_) {
        if (existing.instanceId == id && id != -1) {
            SDL_GameControllerClose(ctrl);
            return;
        }
    }

    const char* rawName = SDL_GameControllerName(ctrl);
    std::string name = rawName ? rawName : "Bluetooth Controller";
    ControllerFamily family = classifyController(ctrl, name);

    pads_.push_back(ConnectedPad{
        .instanceId = id,
        .handle = ctrl,
        .name = name,
        .family = family,
    });

    SDL_GameControllerRumble(ctrl, 0x2000, 0x4000, 120);
    pendingToast_ = "Controller connected: " + name;
}

void GamepadManager::closeControllerByInstanceId(SDL_JoystickID id) {
    for (auto it = pads_.begin(); it != pads_.end(); ++it) {
        if (it->instanceId == id) {
            pendingToast_ = "Controller disconnected: " + it->name;
            if (it->handle) {
                SDL_GameControllerClose(it->handle);
            }
            pads_.erase(it);
            break;
        }
    }
}

void GamepadManager::syncImGuiGamepads() {
    std::vector<SDL_GameController*> handles;
    handles.reserve(pads_.size());
    for (const auto& p : pads_) {
        if (p.handle) {
            handles.push_back(p.handle);
        }
    }
    ImGui_ImplSDL2_SetGamepadMode(
        ImGui_ImplSDL2_GamepadMode_Manual,
        handles.empty() ? nullptr : handles.data(),
        static_cast<int>(handles.size()));
}

void GamepadManager::processEvent(const SDL_Event& ev) {
    if (ev.type == SDL_CONTROLLERDEVICEADDED) {
        if (SDL_IsGameController(ev.cdevice.which)) {
            openControllerAtIndex(ev.cdevice.which);
            syncImGuiGamepads();
        }
    } else if (ev.type == SDL_CONTROLLERDEVICEREMOVED) {
        closeControllerByInstanceId(ev.cdevice.which);
        syncImGuiGamepads();
    }
}

bool GamepadManager::updateRepeat(RepeatState& state, bool isDown, float dt) {
    if (!isDown) {
        state.held = false;
        state.timer = 0.0f;
        state.initialFired = false;
        return false;
    }

    if (!state.held) {
        state.held = true;
        state.timer = 0.0f;
        state.initialFired = true;
        return true;
    }

    state.timer += dt;
    constexpr float kInitialDelay = 0.38f;
    constexpr float kRepeatInterval = 0.11f;
    if (state.timer >= kInitialDelay) {
        state.timer -= kRepeatInterval;
        return true;
    }
    return false;
}

GamepadFrameActions GamepadManager::pollFrame(float dt) {
    GamepadFrameActions actions;
    if (pads_.empty()) {
        prevA_ = prevB_ = prevX_ = prevY_ = false;
        prevLB_ = prevRB_ = prevStart_ = prevBack_ = false;
        prevLT_ = prevRT_ = false;
        return actions;
    }

    auto anyBtn = [&](SDL_GameControllerButton btn) -> bool {
        for (const auto& p : pads_) {
            if (p.handle && SDL_GameControllerGetButton(p.handle, btn) != 0) {
                return true;
            }
        }
        return false;
    };

    auto maxAxis = [&](SDL_GameControllerAxis axis) -> float {
        float best = 0.0f;
        for (const auto& p : pads_) {
            if (!p.handle) continue;
            float v = normalizeAxis(SDL_GameControllerGetAxis(p.handle, axis));
            if (std::fabs(v) > std::fabs(best)) {
                best = v;
            }
        }
        return best;
    };

    const bool a = anyBtn(SDL_CONTROLLER_BUTTON_A);
    const bool b = anyBtn(SDL_CONTROLLER_BUTTON_B);
    const bool x = anyBtn(SDL_CONTROLLER_BUTTON_X);
    const bool y = anyBtn(SDL_CONTROLLER_BUTTON_Y);
    const bool lb = anyBtn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    const bool rb = anyBtn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    const bool start = anyBtn(SDL_CONTROLLER_BUTTON_START);
    const bool back = anyBtn(SDL_CONTROLLER_BUTTON_BACK);

    const float ltVal = maxAxis(SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    const float rtVal = maxAxis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    const bool lt = ltVal > 0.55f;
    const bool rt = rtVal > 0.55f;

    const bool dLeft = anyBtn(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    const bool dRight = anyBtn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    const bool dUp = anyBtn(SDL_CONTROLLER_BUTTON_DPAD_UP);
    const bool dDown = anyBtn(SDL_CONTROLLER_BUTTON_DPAD_DOWN);

    actions.confirm = a && !prevA_;
    actions.back = b && !prevB_;
    actions.secondaryAction = x && !prevX_;
    actions.tertiaryAction = y && !prevY_;
    actions.tabPrev = lb && !prevLB_;
    actions.tabNext = rb && !prevRB_;
    actions.togglePlayPause = (start && !prevStart_) || actions.confirm;
    actions.openMenu = start && !prevStart_;
    actions.toggleFullscreen = back && !prevBack_;
    actions.seekBackLarge = lt && !prevLT_;
    actions.seekFwdLarge = rt && !prevRT_;

    actions.dpadLeft = updateRepeat(repLeft_, dLeft, dt);
    actions.dpadRight = updateRepeat(repRight_, dRight, dt);
    actions.dpadUp = updateRepeat(repUp_, dUp, dt);
    actions.dpadDown = updateRepeat(repDown_, dDown, dt);

    float ry = maxAxis(SDL_CONTROLLER_AXIS_RIGHTY);
    if (std::fabs(ry) > 0.25f) {
        actions.rightStickY = ry;
    }

    actions.anyActivity = a || b || x || y || lb || rb || start || back || lt ||
                          rt || dLeft || dRight || dUp || dDown ||
                          std::fabs(actions.rightStickY) > 0.0f;

    prevA_ = a;
    prevB_ = b;
    prevX_ = x;
    prevY_ = y;
    prevLB_ = lb;
    prevRB_ = rb;
    prevStart_ = start;
    prevBack_ = back;
    prevLT_ = lt;
    prevRT_ = rt;

    return actions;
}

bool GamepadManager::hasController() const {
    return !pads_.empty();
}

std::string GamepadManager::primaryControllerName() const {
    if (pads_.empty()) return "";
    return pads_.front().name;
}

ControllerFamily GamepadManager::primaryFamily() const {
    if (pads_.empty()) return ControllerFamily::None;
    return pads_.front().family;
}

std::string GamepadManager::consumeToast() {
    std::string out = std::move(pendingToast_);
    pendingToast_.clear();
    return out;
}

void GamepadManager::rumbleTap(uint16_t low, uint16_t high, uint32_t ms) {
    if (!pads_.empty() && pads_.front().handle) {
        SDL_GameControllerRumble(pads_.front().handle, low, high, ms);
    }
}

} // namespace mmc::input
