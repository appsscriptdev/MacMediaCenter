#pragma once

#include "../auth/OAuthPKCE.hpp"
#include "../drive/DriveClient.hpp"
#include "../library/LibraryDatabase.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <optional>
#include <string>
#include <vector>

struct mpv_handle;
struct mpv_render_context;

namespace mmc::player {

class MpvEngine {
public:
    MpvEngine() = default;
    ~MpvEngine();

    MpvEngine(const MpvEngine&) = delete;
    MpvEngine& operator=(const MpvEngine&) = delete;

    bool initialize();
    void shutdown();

    bool play(const library::MediaItem& item,
              auth::OAuthPKCE& oauth,
              drive::DriveClient& drive);
    void stop();

    // Must be called each frame on the main thread.
    void tick(auth::OAuthPKCE& oauth);

    // Renders a BGRA frame into bgraBuf if mpv has a new frame.
    // Returns true if bgraBuf was updated with a new frame.
    bool renderFrameIfNeeded(int maxWidth,
                             int maxHeight,
                             std::vector<uint8_t>& bgraBuf,
                             int& outWidth,
                             int& outHeight);

    void togglePause();
    void setPaused(bool paused);
    void seekAbsolute(double seconds);
    void seekRelative(double deltaSeconds);
    void setVolume(double volume);
    void toggleMute();
    void cycleSubtitles();
    void cycleAudio();

    bool isActive() const { return active_; }
    bool isPaused() const { return paused_; }
    bool isMuted() const { return muted_; }
    bool isBuffering() const { return buffering_; }
    bool isEofReached() const { return eofReached_; }
    double currentTime() const { return timePos_; }
    double duration() const { return duration_; }
    double volume() const { return volume_; }
    int videoWidth() const { return videoWidth_; }
    int videoHeight() const { return videoHeight_; }
    std::string lastError() const { return lastError_; }
    const std::optional<library::MediaItem>& currentItem() const { return currentItem_; }

private:
    static void onMpvRenderUpdate(void* ctx);
    void processEvents();
    void maybeApplyPendingSubtitle();

    mpv_handle* mpv_ = nullptr;
    mpv_render_context* renderCtx_ = nullptr;
    std::atomic<bool> needsRedraw_{false};

    bool active_ = false;
    bool fileLoaded_ = false;
    bool paused_ = false;
    bool muted_ = false;
    bool buffering_ = false;
    bool eofReached_ = false;
    double timePos_ = 0.0;
    double duration_ = 0.0;
    double volume_ = 100.0;
    int videoWidth_ = 0;
    int videoHeight_ = 0;

    std::string lastError_;
    std::string activeAccessToken_;
    std::chrono::steady_clock::time_point lastTokenCheck_;
    std::future<std::string> tokenRefreshFuture_;

    std::optional<library::MediaItem> currentItem_;
    std::future<bool> subtitleDownloadFuture_;
    std::string pendingSubtitlePath_;
    bool subtitleAttached_ = false;
};

} // namespace mmc::player
