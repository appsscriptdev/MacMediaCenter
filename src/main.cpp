#include "auth/OAuthPKCE.hpp"
#include "drive/DriveClient.hpp"
#include "input/GamepadManager.hpp"
#include "library/LibraryDatabase.hpp"
#include "library/TmdbMetadata.hpp"
#include "platform/GooglePickerBridge.hpp"
#include "platform/KeychainBridge.hpp"
#include "platform/MetalRenderer.hpp"
#include "player/MpvEngine.hpp"
#include "torrent/TorrentManager.hpp"
#include "ui/LibraryView.hpp"
#include "ui/PlayerOverlay.hpp"
#include "ui/SetupWizard.hpp"
#include "ui/UiTheme.hpp"

#include <SDL.h>
#include <curl/curl.h>

#include "imgui.h"
#include "imgui_impl_sdl2.h"

#include <chrono>
#include <clocale>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr const char* kKeyGoogleClientId = "cfg_google_client_id";
constexpr const char* kKeyGoogleClientSecret = "cfg_google_client_secret";
constexpr const char* kKeyGooglePickerKey = "cfg_google_picker_api_key";
constexpr const char* kKeyTmdbKey = "cfg_tmdb_api_key";

void applyCinemaTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.GrabRounding = 6.0f;
    style.ScrollbarRounding = 8.0f;
    style.ScrollbarSize = 12.0f;
    style.WindowPadding = ImVec2(18, 16);
    style.FramePadding = ImVec2(14, 9);
    style.ItemSpacing = ImVec2(12, 10);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.039f, 0.043f, 0.059f, 1.00f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.055f, 0.060f, 0.080f, 1.00f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.12f, 0.14f, 0.19f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.18f, 0.21f, 0.28f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.16f, 0.19f, 0.25f, 0.92f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.24f, 0.28f, 0.37f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.90f, 0.07f, 0.14f, 1.00f);
    colors[ImGuiCol_NavHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.95f);
}

mmc::ui::UiFonts loadCinemaFonts(ImGuiIO& io) {
    mmc::ui::UiFonts fonts;
    const char* sfFont = "/System/Library/Fonts/SFNS.ttf";
    const char* helvFont = "/System/Library/Fonts/Helvetica.ttc";
    const char* fontPath =
        std::filesystem::exists(sfFont)
            ? sfFont
            : (std::filesystem::exists(helvFont) ? helvFont : nullptr);

    if (fontPath) {
        fonts.body = io.Fonts->AddFontFromFileTTF(fontPath, 19.0f);
        fonts.title = io.Fonts->AddFontFromFileTTF(fontPath, 28.0f);
        fonts.hero = io.Fonts->AddFontFromFileTTF(fontPath, 50.0f);
        fonts.small = io.Fonts->AddFontFromFileTTF(fontPath, 15.0f);
    } else {
        fonts.body = io.Fonts->AddFontDefault();
        fonts.title = fonts.body;
        fonts.hero = fonts.body;
        fonts.small = fonts.body;
    }
    return fonts;
}

mmc::ui::AppCredentials loadCredentialsFromKeychain() {
    mmc::ui::AppCredentials creds;
    if (auto v = mmc::platform::loadKeychainSecret(kKeyGoogleClientId)) {
        creds.googleClientId = *v;
    }
    if (auto v = mmc::platform::loadKeychainSecret(kKeyGoogleClientSecret)) {
        creds.googleClientSecret = *v;
    }
    if (auto v = mmc::platform::loadKeychainSecret(kKeyGooglePickerKey)) {
        creds.googlePickerApiKey = *v;
    }
    if (auto v = mmc::platform::loadKeychainSecret(kKeyTmdbKey)) {
        creds.tmdbApiKey = *v;
    }
    return creds;
}

void saveCredentialsToKeychain(const mmc::ui::AppCredentials& creds) {
    mmc::platform::saveKeychainSecret(kKeyGoogleClientId, creds.googleClientId);
    mmc::platform::saveKeychainSecret(kKeyGoogleClientSecret, creds.googleClientSecret);
    mmc::platform::saveKeychainSecret(kKeyGooglePickerKey, creds.googlePickerApiKey);
    mmc::platform::saveKeychainSecret(kKeyTmdbKey, creds.tmdbApiKey);
}

} // namespace

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    // Required by libmpv before mpv_create()
    std::setlocale(LC_NUMERIC, "C");
    curl_global_init(CURL_GLOBAL_DEFAULT);

    // Enable HIDAPI Bluetooth controller support (Xbox 360/One/Series, Switch Pro/Joy-Con, PS4/PS5)
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_JOY_CONS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX_360, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX_360_WIRELESS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_8BITDO, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "metal");

    Uint32 sdlFlags = SDL_INIT_VIDEO | SDL_INIT_TIMER |
                      SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK |
                      SDL_INIT_HAPTIC;
    if (SDL_Init(sdlFlags) != 0) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER |
                     SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
            curl_global_cleanup();
            return 1;
        }
    }

    mmc::ui::AppCredentials creds = loadCredentialsFromKeychain();

    mmc::auth::OAuthPKCE oauth;
    oauth.setClientCredentials(creds.googleClientId, creds.googleClientSecret);

    mmc::library::LibraryDatabase db;
    db.open();

    mmc::library::TmdbMetadata tmdb;
    tmdb.setApiKey(creds.tmdbApiKey);

    SDL_Window* window = SDL_CreateWindow(
        "Mac Media Center",
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        1440,
        900,
        SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE |
            SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!window) {
        db.close();
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    mmc::ui::UiFonts fonts = loadCinemaFonts(io);
    applyCinemaTheme();

    mmc::platform::MetalRenderer renderer;
    if (!renderer.initialize(window)) {
        ImGui::DestroyContext();
        SDL_DestroyWindow(window);
        db.close();
        SDL_Quit();
        curl_global_cleanup();
        return 1;
    }

    mmc::input::GamepadManager gamepadMgr;
    gamepadMgr.initialize();

    mmc::drive::DriveClient drive(oauth, db, tmdb);
    mmc::player::MpvEngine mpv;
    mpv.initialize();

    std::mutex mainQueueMutex;
    std::vector<std::function<void()>> mainQueue;
    auto postToMain = [&](std::function<void()> fn) {
        std::lock_guard<std::mutex> lock(mainQueueMutex);
        mainQueue.push_back(std::move(fn));
    };

    bool isPlayingView = false;
    bool isFullscreen = true;
    bool mouseInsideWindow = true;
    void* videoTex = nullptr;
    int videoTexW = 0;
    int videoTexH = 0;
    std::vector<uint8_t> videoBgraBuf;
    auto lastProgressSave = std::chrono::steady_clock::now();
    auto lastFrameTime = std::chrono::steady_clock::now();

    std::string toastText;
    auto toastUntil = std::chrono::steady_clock::now();

    auto toggleFullscreen = [&]() {
        isFullscreen = !isFullscreen;
        SDL_SetWindowFullscreen(
            window, isFullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    };

    auto saveCurrentProgress = [&]() {
        if (mpv.isActive() && mpv.currentItem().has_value()) {
            db.updatePlaybackProgress(mpv.currentItem()->fileId,
                                      mpv.currentTime(),
                                      mpv.duration());
        }
    };

    mmc::ui::LibraryView* libraryViewPtr = nullptr;
    mmc::ui::SetupWizard* setupWizardPtr = nullptr;

    mmc::torrent::TorrentManager torrentMgr(drive, db, [&]() {
        postToMain([&]() {
            if (libraryViewPtr) {
                libraryViewPtr->markDirty();
                libraryViewPtr->setStatusBanner(
                    "Torrent uploaded to Google Drive & local storage cleared!", false);
            }
        });
    });
    torrentMgr.initialize();

    auto triggerSignIn = [&]() {
        oauth.startAuthAsync([&](bool ok, const std::string& err) {
            postToMain([&, ok, err]() {
                mmc::platform::bringAppToFront();
                if (libraryViewPtr) {
                    if (ok) {
                        libraryViewPtr->setStatusBanner(
                            "Signed in as " + oauth.userEmail(), false);
                    } else {
                        libraryViewPtr->setStatusBanner(err, true);
                    }
                    libraryViewPtr->markDirty();
                }
                if (setupWizardPtr && setupWizardPtr->isOpen()) {
                    setupWizardPtr->setStatusMessage(
                        ok ? ("Signed in as " + oauth.userEmail()) : err, !ok);
                }
                if (ok && !db.getAuthorizedFolders().empty()) {
                    drive.startSyncAll([&]() {
                        postToMain([&]() {
                            if (libraryViewPtr) {
                                libraryViewPtr->markDirty();
                            }
                        });
                    });
                }
            });
        });
    };

    auto triggerAddFolder = [&]() {
        std::string token = oauth.getValidAccessToken();
        if (token.empty()) {
            if (libraryViewPtr) {
                libraryViewPtr->setStatusBanner("Please sign in with Google first.", true);
            }
            if (setupWizardPtr && setupWizardPtr->isOpen()) {
                setupWizardPtr->setStatusMessage("Please sign in with Google first.", true);
            }
            return;
        }
        if (creds.googlePickerApiKey.empty()) {
            if (libraryViewPtr) {
                libraryViewPtr->setStatusBanner(
                    "Please set Google Picker API Key in Settings.", true);
            }
            if (setupWizardPtr && setupWizardPtr->isOpen()) {
                setupWizardPtr->setStatusMessage(
                    "Please enter your Google Picker API Key.", true);
            }
            return;
        }
        std::string appId =
            mmc::platform::extractGoogleProjectNumber(creds.googleClientId);
        if (libraryViewPtr) {
            libraryViewPtr->setStatusBanner(
                "Opening Google Drive Picker in your browser...", false);
        }
        if (setupWizardPtr && setupWizardPtr->isOpen()) {
            setupWizardPtr->setStatusMessage(
                "Opening Google Drive Picker in your browser...", false);
        }
        mmc::platform::openGoogleDriveFolderPicker(
            token,
            creds.googlePickerApiKey,
            appId,
            [&](std::vector<mmc::DriveFolder> folders) {
                postToMain([&, folders = std::move(folders)]() {
                    if (folders.empty()) return;
                    for (const auto& f : folders) {
                        mmc::library::AuthorizedFolder af;
                        af.folderId = f.id;
                        af.name = f.name;
                        db.upsertAuthorizedFolder(af);
                    }
                    if (libraryViewPtr) {
                        libraryViewPtr->markDirty();
                        libraryViewPtr->setStatusBanner(
                            "Added " + std::to_string(folders.size()) +
                                " folder(s). Syncing...",
                            false);
                    }
                    if (setupWizardPtr && setupWizardPtr->isOpen()) {
                        setupWizardPtr->setStatusMessage(
                            "Added " + std::to_string(folders.size()) +
                                " folder(s)! Indexing in background...",
                            false);
                    }
                    drive.startSyncAll([&]() {
                        postToMain([&]() {
                            if (libraryViewPtr) {
                                libraryViewPtr->markDirty();
                            }
                        });
                    });
                });
            });
    };

    auto saveCreds = [&](const mmc::ui::AppCredentials& updated) {
        creds = updated;
        saveCredentialsToKeychain(creds);
        oauth.setClientCredentials(creds.googleClientId, creds.googleClientSecret);
        tmdb.setApiKey(creds.tmdbApiKey);
        if (libraryViewPtr) {
            libraryViewPtr->updateCredentials(creds);
        }
    };

    mmc::ui::LibraryCallbacks libCallbacks{
        .onPlayMedia =
            [&](const mmc::library::MediaItem& item) {
                if (mpv.play(item, oauth, drive)) {
                    isPlayingView = true;
                    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
                    gamepadMgr.rumbleTap(0x1600, 0x2600, 50);
                    lastProgressSave = std::chrono::steady_clock::now();
                } else if (libraryViewPtr) {
                    libraryViewPtr->setStatusBanner(mpv.lastError(), true);
                }
            },
        .onSignIn = triggerSignIn,
        .onSignOut =
            [&]() {
                drive.cancelSync();
                oauth.signOut();
                if (libraryViewPtr) {
                    libraryViewPtr->setStatusBanner("Signed out.", false);
                    libraryViewPtr->markDirty();
                }
            },
        .onAddDriveFolder = triggerAddFolder,
        .onSaveCredentials = saveCreds,
        .onOpenSetupWizard =
            [&]() {
                if (setupWizardPtr) setupWizardPtr->open(creds);
            },
        .onToggleFullscreen = toggleFullscreen,
    };

    mmc::ui::LibraryView libraryView(
        oauth, db, drive, torrentMgr, renderer, fonts, creds, std::move(libCallbacks));
    libraryViewPtr = &libraryView;

    mmc::ui::SetupWizard setupWizard(
        oauth,
        db,
        drive,
        fonts,
        creds,
        mmc::ui::SetupWizardCallbacks{
            .onSaveCredentials = saveCreds,
            .onSignIn = triggerSignIn,
            .onAddDriveFolder = triggerAddFolder,
            .onFinished = [&]() { libraryView.markDirty(); },
        });
    setupWizardPtr = &setupWizard;

    if (!oauth.isAuthenticated() || db.getAuthorizedFolders().empty()) {
        setupWizard.open(creds);
    }

    mmc::ui::PlayerOverlay playerOverlay(
        fonts,
        mmc::ui::PlayerCallbacks{
            .onBackToLibrary =
                [&]() {
                    postToMain([&]() {
                        saveCurrentProgress();
                        mpv.stop();
                        renderer.clearVideoTexture();
                        videoTex = nullptr;
                        isPlayingView = false;
                        SDL_ShowCursor(SDL_ENABLE);
                        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
                        libraryView.markDirty();
                    });
                },
            .onToggleFullscreen = toggleFullscreen,
        });

    bool running = true;
    while (running) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - lastFrameTime).count();
        lastFrameTime = now;

        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            gamepadMgr.processEvent(event);

            if (event.type == SDL_QUIT) {
                running = false;
            } else if (event.type == SDL_MOUSEMOTION) {
                mouseInsideWindow = true;
            } else if (event.type == SDL_WINDOWEVENT) {
                if (event.window.event == SDL_WINDOWEVENT_CLOSE &&
                    event.window.windowID == SDL_GetWindowID(window)) {
                    running = false;
                } else if (event.window.event == SDL_WINDOWEVENT_LEAVE) {
                    mouseInsideWindow = false;
                } else if (event.window.event == SDL_WINDOWEVENT_ENTER) {
                    mouseInsideWindow = true;
                }
            }
        }

        // Check controller connect/disconnect toasts
        std::string padToast = gamepadMgr.consumeToast();
        if (!padToast.empty()) {
            toastText = padToast;
            toastUntil = now + std::chrono::seconds(3);
        }

        // Drain main-thread callback queue
        {
            std::vector<std::function<void()>> pending;
            {
                std::lock_guard<std::mutex> lock(mainQueueMutex);
                pending.swap(mainQueue);
            }
            for (auto& fn : pending) {
                fn();
            }
        }

        mmc::input::GamepadFrameActions gamepad = gamepadMgr.pollFrame(dt);
        mpv.tick(oauth);

        if (isPlayingView) {
            int winW = 0, winH = 0;
            SDL_Metal_GetDrawableSize(window, &winW, &winH);
            int outW = 0, outH = 0;
            if (mpv.renderFrameIfNeeded(winW, winH, videoBgraBuf, outW, outH)) {
                videoTex = renderer.updateVideoTexture(videoBgraBuf.data(), outW, outH);
                videoTexW = outW;
                videoTexH = outH;
            }

            if (std::chrono::duration_cast<std::chrono::seconds>(
                    now - lastProgressSave)
                    .count() >= 5) {
                saveCurrentProgress();
                lastProgressSave = now;
            }
        } else if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F)) {
            toggleFullscreen();
        }

        renderer.beginFrame();
        if (isPlayingView) {
            playerOverlay.render(mpv, videoTex, videoTexW, videoTexH,
                                 gamepad, gamepadMgr.hasController(),
                                 mouseInsideWindow);
        } else if (setupWizard.isOpen()) {
            setupWizard.render(gamepad);
        } else {
            libraryView.render(gamepad, gamepadMgr, isFullscreen);
        }

        // Render controller toast if active
        if (!toastText.empty() && now < toastUntil) {
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(
                ImVec2(vp->WorkPos.x + vp->WorkSize.x - 360.0f, vp->WorkPos.y + 84.0f));
            ImGui::SetNextWindowSize(ImVec2(330.0f, 44.0f));
            ImGui::SetNextWindowBgAlpha(0.88f);
            ImGui::Begin("##PadToast", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs |
                             ImGuiWindowFlags_NoSavedSettings);
            ImGui::TextColored(ImVec4(0.38f, 0.88f, 0.56f, 1.0f),
                               "%s", toastText.c_str());
            ImGui::End();
        }

        renderer.endFrame();
    }

    SDL_ShowCursor(SDL_ENABLE);
    saveCurrentProgress();
    torrentMgr.shutdown();
    drive.cancelSync();
    oauth.cancelAuth();
    mpv.shutdown();
    db.close();
    gamepadMgr.shutdown();
    renderer.shutdown();
    ImGui::DestroyContext();
    SDL_DestroyWindow(window);
    SDL_Quit();
    curl_global_cleanup();
    return 0;
}
