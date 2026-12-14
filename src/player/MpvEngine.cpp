#include "MpvEngine.hpp"

#include <mpv/client.h>
#include <mpv/render.h>

#include <algorithm>
#include <cstring>

namespace mmc::player {

MpvEngine::~MpvEngine() {
    shutdown();
}

void MpvEngine::onMpvRenderUpdate(void* ctx) {
    auto* self = static_cast<MpvEngine*>(ctx);
    if (self) {
        self->needsRedraw_.store(true, std::memory_order_release);
    }
}

bool MpvEngine::initialize() {
    if (mpv_) {
        return true;
    }

    mpv_ = mpv_create();
    if (!mpv_) {
        lastError_ = "mpv_create() failed.";
        return false;
    }

    mpv_set_option_string(mpv_, "vo", "libmpv");
    mpv_set_option_string(mpv_, "hwdec", "videotoolbox");
    mpv_set_option_string(mpv_, "keep-open", "yes");
    mpv_set_option_string(mpv_, "cache", "yes");
    mpv_set_option_string(mpv_, "demuxer-max-bytes", "150MiB");
    mpv_set_option_string(mpv_, "ytdl", "no");

    if (mpv_initialize(mpv_) < 0) {
        lastError_ = "mpv_initialize() failed.";
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
        return false;
    }

    mpv_observe_property(mpv_, 0, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 0, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 0, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 0, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 0, "mute", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 0, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 0, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 0, "video-params/w", MPV_FORMAT_INT64);
    mpv_observe_property(mpv_, 0, "video-params/h", MPV_FORMAT_INT64);

    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_SW)},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    if (mpv_render_context_create(&renderCtx_, mpv_, params) < 0) {
        lastError_ = "mpv_render_context_create(SW) failed.";
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
        return false;
    }

    mpv_render_context_set_update_callback(renderCtx_, &MpvEngine::onMpvRenderUpdate, this);
    return true;
}

void MpvEngine::shutdown() {
    if (renderCtx_) {
        mpv_render_context_set_update_callback(renderCtx_, nullptr, nullptr);
        mpv_render_context_free(renderCtx_);
        renderCtx_ = nullptr;
    }
    if (mpv_) {
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
    }
    active_ = false;
}

bool MpvEngine::play(const library::MediaItem& item,
                     auth::OAuthPKCE& oauth,
                     drive::DriveClient& drive) {
    if (!mpv_ && !initialize()) {
        return false;
    }

    std::string token = oauth.getValidAccessToken();
    if (token.empty()) {
        lastError_ = "Not authenticated with Google Drive.";
        return false;
    }

    activeAccessToken_ = token;
    lastTokenCheck_ = std::chrono::steady_clock::now();
    currentItem_ = item;
    active_ = true;
    fileLoaded_ = false;
    eofReached_ = false;
    buffering_ = true;
    paused_ = false;
    timePos_ = item.resumeSec;
    duration_ = item.durationSec;
    subtitleAttached_ = false;
    pendingSubtitlePath_.clear();
    lastError_.clear();

    // Inject OAuth Bearer token into libmpv HTTP demuxer
    std::string header = "Authorization: Bearer " + token;
    mpv_set_option_string(mpv_, "http-header-fields", header.c_str());

    // Resume position if > 5s and not near the end
    if (item.resumeSec > 5.0 &&
        (item.durationSec <= 0.0 || item.resumeSec < item.durationSec - 15.0)) {
        std::string startStr = std::to_string(item.resumeSec);
        mpv_set_option_string(mpv_, "start", startStr.c_str());
    } else {
        mpv_set_option_string(mpv_, "start", "0");
    }

    int unpause = 0;
    mpv_set_property(mpv_, "pause", MPV_FORMAT_FLAG, &unpause);

    const std::string driveStreamUrl =
        "https://www.googleapis.com/drive/v3/files/" + item.fileId + "?alt=media";
    const char* cmd[] = {"loadfile", driveStreamUrl.c_str(), nullptr};
    if (mpv_command(mpv_, cmd) < 0) {
        lastError_ = "mpv loadfile failed.";
        active_ = false;
        return false;
    }

    // Download external subtitle asynchronously if paired
    if (!item.subtitleFileId.empty()) {
        pendingSubtitlePath_ = "/tmp/mmc_sub_" + item.fileId + ".srt";
        std::string subId = item.subtitleFileId;
        std::string dest = pendingSubtitlePath_;
        subtitleDownloadFuture_ = std::async(
            std::launch::async, [&drive, subId, dest]() {
                return drive.downloadFileToPath(subId, dest);
            });
    }

    return true;
}

void MpvEngine::stop() {
    if (!mpv_) return;
    const char* cmd[] = {"stop", nullptr};
    mpv_command(mpv_, cmd);
    active_ = false;
    fileLoaded_ = false;
    buffering_ = false;
    currentItem_.reset();
    pendingSubtitlePath_.clear();
    subtitleAttached_ = false;
}

void MpvEngine::maybeApplyPendingSubtitle() {
    if (!mpv_ || !fileLoaded_ || subtitleAttached_ || pendingSubtitlePath_.empty()) {
        return;
    }
    if (subtitleDownloadFuture_.valid() &&
        subtitleDownloadFuture_.wait_for(std::chrono::milliseconds(0)) ==
            std::future_status::ready) {
        bool ok = subtitleDownloadFuture_.get();
        subtitleAttached_ = true;
        if (ok) {
            const char* cmd[] = {"sub-add", pendingSubtitlePath_.c_str(), "select", nullptr};
            mpv_command(mpv_, cmd);
        }
    }
}

void MpvEngine::processEvents() {
    if (!mpv_) return;
    while (true) {
        mpv_event* ev = mpv_wait_event(mpv_, 0.0);
        if (!ev || ev->event_id == MPV_EVENT_NONE) {
            break;
        }
        switch (ev->event_id) {
            case MPV_EVENT_FILE_LOADED: {
                fileLoaded_ = true;
                buffering_ = false;
                maybeApplyPendingSubtitle();
                break;
            }
            case MPV_EVENT_END_FILE: {
                auto* eof = static_cast<mpv_event_end_file*>(ev->data);
                if (eof && eof->reason == MPV_END_FILE_REASON_ERROR) {
                    lastError_ = "Playback error: " +
                                 std::string(mpv_error_string(eof->error));
                    buffering_ = false;
                }
                break;
            }
            case MPV_EVENT_PROPERTY_CHANGE: {
                auto* prop = static_cast<mpv_event_property*>(ev->data);
                if (!prop || !prop->data) break;
                if (std::strcmp(prop->name, "time-pos") == 0 &&
                    prop->format == MPV_FORMAT_DOUBLE) {
                    timePos_ = *static_cast<double*>(prop->data);
                } else if (std::strcmp(prop->name, "duration") == 0 &&
                           prop->format == MPV_FORMAT_DOUBLE) {
                    duration_ = *static_cast<double*>(prop->data);
                } else if (std::strcmp(prop->name, "pause") == 0 &&
                           prop->format == MPV_FORMAT_FLAG) {
                    paused_ = (*static_cast<int*>(prop->data)) != 0;
                } else if (std::strcmp(prop->name, "volume") == 0 &&
                           prop->format == MPV_FORMAT_DOUBLE) {
                    volume_ = *static_cast<double*>(prop->data);
                } else if (std::strcmp(prop->name, "mute") == 0 &&
                           prop->format == MPV_FORMAT_FLAG) {
                    muted_ = (*static_cast<int*>(prop->data)) != 0;
                } else if (std::strcmp(prop->name, "eof-reached") == 0 &&
                           prop->format == MPV_FORMAT_FLAG) {
                    eofReached_ = (*static_cast<int*>(prop->data)) != 0;
                } else if (std::strcmp(prop->name, "paused-for-cache") == 0 &&
                           prop->format == MPV_FORMAT_FLAG) {
                    buffering_ = (*static_cast<int*>(prop->data)) != 0;
                } else if (std::strcmp(prop->name, "video-params/w") == 0 &&
                           prop->format == MPV_FORMAT_INT64) {
                    videoWidth_ = static_cast<int>(*static_cast<int64_t*>(prop->data));
                } else if (std::strcmp(prop->name, "video-params/h") == 0 &&
                           prop->format == MPV_FORMAT_INT64) {
                    videoHeight_ = static_cast<int>(*static_cast<int64_t*>(prop->data));
                }
                break;
            }
            default:
                break;
        }
    }
}

void MpvEngine::tick(auth::OAuthPKCE& oauth) {
    if (!mpv_) return;
    processEvents();
    maybeApplyPendingSubtitle();

    if (!active_) return;

    // Check completed async token refresh
    if (tokenRefreshFuture_.valid() &&
        tokenRefreshFuture_.wait_for(std::chrono::milliseconds(0)) ==
            std::future_status::ready) {
        std::string newToken = tokenRefreshFuture_.get();
        if (!newToken.empty() && newToken != activeAccessToken_) {
            activeAccessToken_ = newToken;
            std::string header = "Authorization: Bearer " + newToken;
            mpv_set_property_string(mpv_, "http-header-fields", header.c_str());
        }
    }

    // Mid-playback token refresh check every 60 seconds
    auto now = std::chrono::steady_clock::now();
    if (!tokenRefreshFuture_.valid() &&
        std::chrono::duration_cast<std::chrono::seconds>(now - lastTokenCheck_)
                .count() >= 60) {
        lastTokenCheck_ = now;
        tokenRefreshFuture_ = std::async(
            std::launch::async, [&oauth]() { return oauth.getValidAccessToken(); });
    }
}

bool MpvEngine::renderFrameIfNeeded(int maxWidth,
                                    int maxHeight,
                                    std::vector<uint8_t>& bgraBuf,
                                    int& outWidth,
                                    int& outHeight) {
    if (!renderCtx_ || !active_ || maxWidth <= 0 || maxHeight <= 0) {
        return false;
    }

    uint64_t flags = mpv_render_context_update(renderCtx_);
    if (!(flags & MPV_RENDER_UPDATE_FRAME) &&
        !needsRedraw_.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }

    int targetW = videoWidth_ > 0 ? std::min(videoWidth_, maxWidth) : maxWidth;
    int targetH = videoHeight_ > 0 ? std::min(videoHeight_, maxHeight) : maxHeight;
    if (targetW <= 0) targetW = maxWidth;
    if (targetH <= 0) targetH = maxHeight;

    size_t stride = static_cast<size_t>(targetW) * 4;
    size_t needed = stride * static_cast<size_t>(targetH);
    if (bgraBuf.size() != needed) {
        bgraBuf.resize(needed);
    }

    int sizeArr[2] = {targetW, targetH};
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_SW_SIZE, sizeArr},
        {MPV_RENDER_PARAM_SW_FORMAT, const_cast<char*>("bgra")},
        {MPV_RENDER_PARAM_SW_STRIDE, &stride},
        {MPV_RENDER_PARAM_SW_POINTER, bgraBuf.data()},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };

    if (mpv_render_context_render(renderCtx_, params) < 0) {
        return false;
    }

    outWidth = targetW;
    outHeight = targetH;
    return true;
}

void MpvEngine::togglePause() {
    if (!mpv_) return;
    const char* cmd[] = {"cycle", "pause", nullptr};
    mpv_command(mpv_, cmd);
}

void MpvEngine::setPaused(bool paused) {
    if (!mpv_) return;
    int flag = paused ? 1 : 0;
    mpv_set_property(mpv_, "pause", MPV_FORMAT_FLAG, &flag);
}

void MpvEngine::seekAbsolute(double seconds) {
    if (!mpv_) return;
    std::string pos = std::to_string(std::max(0.0, seconds));
    const char* cmd[] = {"seek", pos.c_str(), "absolute", nullptr};
    mpv_command(mpv_, cmd);
}

void MpvEngine::seekRelative(double deltaSeconds) {
    if (!mpv_) return;
    std::string delta = std::to_string(deltaSeconds);
    const char* cmd[] = {"seek", delta.c_str(), "relative", nullptr};
    mpv_command(mpv_, cmd);
}

void MpvEngine::setVolume(double volume) {
    if (!mpv_) return;
    double clamped = std::clamp(volume, 0.0, 130.0);
    mpv_set_property(mpv_, "volume", MPV_FORMAT_DOUBLE, &clamped);
}

void MpvEngine::toggleMute() {
    if (!mpv_) return;
    const char* cmd[] = {"cycle", "mute", nullptr};
    mpv_command(mpv_, cmd);
}

void MpvEngine::cycleSubtitles() {
    if (!mpv_) return;
    const char* cmd[] = {"cycle", "sub", nullptr};
    mpv_command(mpv_, cmd);
}

void MpvEngine::cycleAudio() {
    if (!mpv_) return;
    const char* cmd[] = {"cycle", "audio", nullptr};
    mpv_command(mpv_, cmd);
}

} // namespace mmc::player
