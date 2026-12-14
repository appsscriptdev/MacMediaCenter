#include "SetupWizard.hpp"
#include "../platform/KeychainBridge.hpp"

#include <SDL.h>

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace mmc::ui {

namespace {

void copyBuf(char* dst, size_t dstSize, const std::string& src) {
    if (dstSize == 0) return;
    std::snprintf(dst, dstSize, "%s", src.c_str());
}

std::string trimStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

} // namespace

SetupWizard::SetupWizard(auth::OAuthPKCE& oauth,
                         library::LibraryDatabase& db,
                         drive::DriveClient& drive,
                         const UiFonts& fonts,
                         AppCredentials initialCreds,
                         SetupWizardCallbacks callbacks)
    : oauth_(oauth),
      db_(db),
      drive_(drive),
      fonts_(fonts),
      callbacks_(std::move(callbacks)) {
    copyBuf(clientIdBuf_, sizeof(clientIdBuf_), initialCreds.googleClientId);
    copyBuf(clientSecretBuf_, sizeof(clientSecretBuf_), initialCreds.googleClientSecret);
    copyBuf(pickerKeyBuf_, sizeof(pickerKeyBuf_), initialCreds.googlePickerApiKey);
    copyBuf(tmdbKeyBuf_, sizeof(tmdbKeyBuf_), initialCreds.tmdbApiKey);
}

void SetupWizard::open(const AppCredentials& currentCreds) {
    copyBuf(clientIdBuf_, sizeof(clientIdBuf_), currentCreds.googleClientId);
    copyBuf(clientSecretBuf_, sizeof(clientSecretBuf_), currentCreds.googleClientSecret);
    copyBuf(pickerKeyBuf_, sizeof(pickerKeyBuf_), currentCreds.googlePickerApiKey);
    copyBuf(tmdbKeyBuf_, sizeof(tmdbKeyBuf_), currentCreds.tmdbApiKey);

    scanDownloads();
    statusMsg_.clear();
    statusIsError_ = false;

    if (oauth_.isAuthenticated()) {
        step_ = 3;
    } else if (!currentCreds.googleClientId.empty()) {
        step_ = 2;
    } else {
        step_ = 1;
    }
    open_ = true;
}

void SetupWizard::close() {
    open_ = false;
}

void SetupWizard::setStatusMessage(const std::string& msg, bool isError) {
    statusMsg_ = msg;
    statusIsError_ = isError;
}

void SetupWizard::scanDownloads() {
    detectedJsonPath_ = findNewestGoogleClientJsonInDownloads();
}

void SetupWizard::handleSmartPaste() {
    char* clip = SDL_GetClipboardText();
    if (!clip) {
        setStatusMessage("Clipboard is empty.", true);
        return;
    }
    std::string text = trimStr(clip);
    SDL_free(clip);

    if (text.empty()) {
        setStatusMessage("Clipboard is empty.", true);
        return;
    }

    std::string cid, csec;
    if (parseGoogleOAuthClientJson(text, cid, csec)) {
        copyBuf(clientIdBuf_, sizeof(clientIdBuf_), cid);
        copyBuf(clientSecretBuf_, sizeof(clientSecretBuf_), csec);
        setStatusMessage("Imported OAuth Client ID & Secret from clipboard!", false);
        return;
    }

    if (text.find(".apps.googleusercontent.com") != std::string::npos) {
        copyBuf(clientIdBuf_, sizeof(clientIdBuf_), text);
        setStatusMessage("Pasted Google OAuth Client ID.", false);
        return;
    }

    if (text.rfind("AIza", 0) == 0) {
        copyBuf(pickerKeyBuf_, sizeof(pickerKeyBuf_), text);
        setStatusMessage("Pasted Google Picker API Key.", false);
        return;
    }

    if (text.size() == 32) {
        copyBuf(tmdbKeyBuf_, sizeof(tmdbKeyBuf_), text);
        setStatusMessage("Pasted 32-char TMDB API Key.", false);
        return;
    }

    setStatusMessage(
        "Clipboard didn't match OAuth JSON, Client ID, or Google API Key.", true);
}

void SetupWizard::render(const input::GamepadFrameActions& gamepad) {
    if (!open_) return;

    // Auto-advance Step 2 -> Step 3 as soon as Google OAuth succeeds
    if (step_ == 2 && oauth_.isAuthenticated()) {
        step_ = 3;
        setStatusMessage("Google Drive connected! Now choose your media folders.", false);
    }

    if (gamepad.back) {
        if (step_ > 1) {
            --step_;
        } else {
            close();
            if (callbacks_.onFinished) callbacks_.onFinished();
            return;
        }
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilledMultiColor(
        vp->Pos,
        ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
        IM_COL32(12, 13, 18, 255),
        IM_COL32(28, 12, 18, 255),
        IM_COL32(10, 11, 16, 255),
        IM_COL32(10, 11, 16, 255));

    const float cardW = std::min(900.0f, vp->WorkSize.x - 80.0f);
    const float cardH = std::min(720.0f, vp->WorkSize.y - 60.0f);
    ImGui::SetNextWindowPos(
        ImVec2(vp->WorkPos.x + (vp->WorkSize.x - cardW) * 0.5f,
               vp->WorkPos.y + (vp->WorkSize.y - cardH) * 0.5f));
    ImGui::SetNextWindowSize(ImVec2(cardW, cardH));

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.08f, 0.11f, 0.96f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36, 30));

    ImGui::Begin("##MMCSetupWizard", nullptr, flags);

    // Header
    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::TextColored(ImVec4(0.90f, 0.07f, 0.14f, 1.0f), "MAC MEDIA CENTER");
    ImGui::SameLine(0, 14);
    ImGui::Text("•  Drive Setup");
    if (fonts_.title) ImGui::PopFont();

    ImGui::SameLine(cardW - 210.0f);
    if (ImGui::Button("Skip Setup", ImVec2(140, 36))) {
        close();
        if (callbacks_.onFinished) callbacks_.onFinished();
        ImGui::End();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
        return;
    }

    ImGui::Spacing();

    // Step indicator pills
    auto drawStepPill = [&](int idx, const char* label) {
        bool active = (step_ == idx);
        bool done = (step_ > idx);
        ImVec4 col = active ? ImVec4(0.88f, 0.08f, 0.14f, 1.0f)
                            : (done ? ImVec4(0.18f, 0.62f, 0.36f, 0.9f)
                                    : ImVec4(0.16f, 0.18f, 0.23f, 0.9f));
        ImGui::PushStyleColor(ImGuiCol_Button, col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
        if (ImGui::Button(label, ImVec2((cardW - 96.0f) / 3.0f, 36))) {
            if (idx <= step_ || (idx == 2 && clientIdBuf_[0] != '\0') ||
                (idx == 3 && oauth_.isAuthenticated())) {
                step_ = idx;
            }
        }
        ImGui::PopStyleColor(2);
    };

    drawStepPill(1, "1. Google Project");
    ImGui::SameLine();
    drawStepPill(2, "2. Sign In");
    ImGui::SameLine();
    drawStepPill(3, "3. Media Folders");

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (step_ == 1) {
        renderStep1Credentials();
    } else if (step_ == 2) {
        renderStep2SignIn();
    } else {
        renderStep3Folders();
    }

    if (!statusMsg_.empty()) {
        ImGui::Spacing();
        ImVec4 col = statusIsError_ ? ImVec4(1.0f, 0.42f, 0.42f, 1.0f)
                                    : ImVec4(0.35f, 0.88f, 0.56f, 1.0f);
        ImGui::TextColored(col, "%s", statusMsg_.c_str());
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void SetupWizard::renderStep1Credentials() {
    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Connect Your Google Drive (Zero-Backend)");
    if (fonts_.title) ImGui::PopFont();

    ImGui::TextWrapped(
        "Mac Media Center connects directly from your Mac to Google Drive with no external server. "
        "Download your Desktop OAuth JSON from Google Cloud Console and import it in one click.");
    ImGui::Spacing();

    // Auto-detected client_secret*.json banner
    if (detectedJsonPath_.has_value()) {
        std::string fname =
            std::filesystem::path(*detectedJsonPath_).filename().string();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.58f, 0.34f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.70f, 0.40f, 1.0f));
        std::string btnLabel = "1-Click Import from Downloads: " + fname;
        if (ImGui::Button(btnLabel.c_str(), ImVec2(-1, 46))) {
            std::string cid, csec;
            if (importGoogleOAuthClientJsonFile(*detectedJsonPath_, cid, csec)) {
                copyBuf(clientIdBuf_, sizeof(clientIdBuf_), cid);
                copyBuf(clientSecretBuf_, sizeof(clientSecretBuf_), csec);
                setStatusMessage("Imported credentials from " + fname + "!", false);
            } else {
                setStatusMessage("Could not parse " + fname, true);
            }
        }
        ImGui::PopStyleColor(2);
        ImGui::Spacing();
    }

    // Quick-action row: Browse JSON, Smart Paste, Scan Downloads
    if (ImGui::Button("Browse OAuth JSON...", ImVec2(220, 40))) {
        if (auto path = platform::openJsonFileDialog()) {
            std::string cid, csec;
            if (importGoogleOAuthClientJsonFile(*path, cid, csec)) {
                copyBuf(clientIdBuf_, sizeof(clientIdBuf_), cid);
                copyBuf(clientSecretBuf_, sizeof(clientSecretBuf_), csec);
                setStatusMessage("Imported OAuth Client JSON!", false);
            } else {
                setStatusMessage("Selected file is not a valid Google OAuth JSON.", true);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Smart Paste (JSON / Key)", ImVec2(230, 40))) {
        handleSmartPaste();
    }
    ImGui::SameLine();
    if (ImGui::Button("Rescan ~/Downloads", ImVec2(190, 40))) {
        scanDownloads();
        setStatusMessage(
            detectedJsonPath_.has_value()
                ? "Found Google OAuth JSON in ~/Downloads."
                : "No client_secret*.json found in ~/Downloads yet.",
            !detectedJsonPath_.has_value());
    }

    ImGui::Spacing();

    // One-click Google Cloud Console deep links
    ImGui::TextDisabled("Need keys? Open Google Cloud Console directly:");
    if (ImGui::Button("1. Enable Drive & Picker APIs", ImVec2(235, 34))) {
        platform::openExternalUrl(
            "https://console.cloud.google.com/flows/enableapi?"
            "apiid=drive.googleapis.com,picker.googleapis.com");
    }
    ImGui::SameLine();
    if (ImGui::Button("2. Create Desktop OAuth", ImVec2(205, 34))) {
        platform::openExternalUrl(
            "https://console.cloud.google.com/apis/credentials/oauthclient");
    }
    ImGui::SameLine();
    if (ImGui::Button("3. Create API Key", ImVec2(165, 34))) {
        platform::openExternalUrl(
            "https://console.cloud.google.com/apis/credentials");
    }
    ImGui::SameLine();
    if (ImGui::Button("4. TMDB Key (Posters)", ImVec2(180, 34))) {
        platform::openExternalUrl("https://www.themoviedb.org/settings/api");
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetNextItemWidth(540);
    ImGui::InputText("Google OAuth Client ID *", clientIdBuf_, sizeof(clientIdBuf_));
    ImGui::SetNextItemWidth(540);
    ImGui::InputText("Google Client Secret (auto-filled)",
                     clientSecretBuf_, sizeof(clientSecretBuf_),
                     ImGuiInputTextFlags_Password);
    ImGui::SetNextItemWidth(540);
    ImGui::InputText("Google Picker API Key *", pickerKeyBuf_, sizeof(pickerKeyBuf_));
    ImGui::SetNextItemWidth(540);
    ImGui::InputText("TMDB API Key (optional, for posters)",
                     tmdbKeyBuf_, sizeof(tmdbKeyBuf_),
                     ImGuiInputTextFlags_Password);

    ImGui::Spacing();

    bool canContinue = (clientIdBuf_[0] != '\0');
    if (!canContinue) ImGui::BeginDisabled();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.08f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.98f, 0.14f, 0.20f, 1.0f));
    if (ImGui::Button("Save & Continue to Google Sign-In  ->", ImVec2(340, 48))) {
        AppCredentials creds{
            .googleClientId = clientIdBuf_,
            .googleClientSecret = clientSecretBuf_,
            .googlePickerApiKey = pickerKeyBuf_,
            .tmdbApiKey = tmdbKeyBuf_,
        };
        if (callbacks_.onSaveCredentials) {
            callbacks_.onSaveCredentials(creds);
        }
        step_ = oauth_.isAuthenticated() ? 3 : 2;
    }
    ImGui::PopStyleColor(2);
    if (!canContinue) ImGui::EndDisabled();
}

void SetupWizard::renderStep2SignIn() {
    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Sign In with Your Google Account");
    if (fonts_.title) ImGui::PopFont();

    ImGui::Spacing();
    ImGui::TextWrapped(
        "Mac Media Center uses local PKCE OAuth with read-only Google Drive access "
        "(drive.readonly) so it can recursively scan all subfolders and sub-subfolders. "
        "Your browser will open Google Sign-In and redirect safely back to 127.0.0.1.");
    ImGui::Spacing();
    ImGui::Spacing();

    if (oauth_.isAuthInProgress()) {
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f),
                           "Waiting for you to complete sign-in in your browser...");
        ImGui::Spacing();
        if (ImGui::Button("Cancel Sign-In", ImVec2(200, 44))) {
            oauth_.cancelAuth();
        }
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.08f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.98f, 0.14f, 0.20f, 1.0f));
        if (ImGui::Button("Sign In with Google", ImVec2(280, 52))) {
            if (callbacks_.onSignIn) callbacks_.onSignIn();
        }
        ImGui::PopStyleColor(2);
    }

    ImGui::Spacing();
    if (ImGui::Button("<- Back to Credentials", ImVec2(210, 38))) {
        step_ = 1;
    }
}

void SetupWizard::renderStep3Folders() {
    if (fonts_.title) ImGui::PushFont(fonts_.title);
    ImGui::Text("Choose Your Google Drive Media Folders");
    if (fonts_.title) ImGui::PopFont();

    std::string email = oauth_.userEmail();
    ImGui::TextColored(ImVec4(0.35f, 0.88f, 0.56f, 1.0f),
                       "Signed in as %s",
                       email.empty() ? "Google User" : email.c_str());
    ImGui::Spacing();

    if (pickerKeyBuf_[0] == '\0') {
        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.32f, 1.0f),
                           "Enter your Google Picker API Key to open the folder picker:");
        ImGui::SetNextItemWidth(440);
        ImGui::InputText("##InlinePickerKey", pickerKeyBuf_, sizeof(pickerKeyBuf_));
        ImGui::SameLine();
        if (ImGui::Button("Save Key", ImVec2(120, 34))) {
            AppCredentials creds{
                .googleClientId = clientIdBuf_,
                .googleClientSecret = clientSecretBuf_,
                .googlePickerApiKey = pickerKeyBuf_,
                .tmdbApiKey = tmdbKeyBuf_,
            };
            if (callbacks_.onSaveCredentials) callbacks_.onSaveCredentials(creds);
        }
        ImGui::Spacing();
    }

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.48f, 0.88f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.58f, 0.98f, 1.0f));
    if (ImGui::Button("Choose Google Drive Folders", ImVec2(300, 48))) {
        if (callbacks_.onAddDriveFolder) callbacks_.onAddDriveFolder();
    }
    ImGui::PopStyleColor(2);

    ImGui::Spacing();
    auto folders = db_.getAuthorizedFolders();
    if (!folders.empty()) {
        ImGui::Text("Authorized Folders (%zu):", folders.size());
        for (const auto& f : folders) {
            ImGui::BulletText("%s", f.name.c_str());
        }
    } else {
        ImGui::TextDisabled("No folders selected yet.");
    }

    auto crawl = drive_.status();
    if (crawl.isCrawling) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f),
                           "Indexing in background: %d videos found...",
                           crawl.videosFound);
    }

    ImGui::Spacing();
    ImGui::Spacing();

    bool hasFolders = !folders.empty();
    if (!hasFolders) ImGui::BeginDisabled();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.08f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.98f, 0.14f, 0.20f, 1.0f));
    if (ImGui::Button("Launch Cinema  ->", ImVec2(260, 52))) {
        close();
        if (callbacks_.onFinished) callbacks_.onFinished();
    }
    ImGui::PopStyleColor(2);
    if (!hasFolders) ImGui::EndDisabled();
}

} // namespace mmc::ui
