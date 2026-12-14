#pragma once

#include "../auth/OAuthPKCE.hpp"
#include "../drive/DriveClient.hpp"
#include "../input/GamepadManager.hpp"
#include "../library/LibraryDatabase.hpp"
#include "UiTheme.hpp"

#include <functional>
#include <optional>
#include <string>

namespace mmc::ui {

struct SetupWizardCallbacks {
    std::function<void(const AppCredentials&)> onSaveCredentials;
    std::function<void()> onSignIn;
    std::function<void()> onAddDriveFolder;
    std::function<void()> onFinished;
};

class SetupWizard {
public:
    SetupWizard(auth::OAuthPKCE& oauth,
                library::LibraryDatabase& db,
                drive::DriveClient& drive,
                const UiFonts& fonts,
                AppCredentials initialCreds,
                SetupWizardCallbacks callbacks);

    void open(const AppCredentials& currentCreds);
    void close();
    bool isOpen() const { return open_; }

    void setStatusMessage(const std::string& msg, bool isError = false);
    void render(const input::GamepadFrameActions& gamepad);

private:
    void scanDownloads();
    void handleSmartPaste();
    void renderStep1Credentials();
    void renderStep2SignIn();
    void renderStep3Folders();

    auth::OAuthPKCE& oauth_;
    library::LibraryDatabase& db_;
    drive::DriveClient& drive_;
    UiFonts fonts_;
    SetupWizardCallbacks callbacks_;

    bool open_ = false;
    int step_ = 1;

    char clientIdBuf_[256] = {};
    char clientSecretBuf_[256] = {};
    char pickerKeyBuf_[256] = {};
    char tmdbKeyBuf_[256] = {};

    std::optional<std::string> detectedJsonPath_;
    std::string statusMsg_;
    bool statusIsError_ = false;
};

} // namespace mmc::ui
