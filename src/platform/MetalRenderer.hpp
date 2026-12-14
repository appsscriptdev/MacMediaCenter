#pragma once

#include <cstdint>
#include <memory>
#include <string>

struct SDL_Window;

namespace mmc::platform {

class MetalRenderer {
public:
    MetalRenderer();
    ~MetalRenderer();

    MetalRenderer(const MetalRenderer&) = delete;
    MetalRenderer& operator=(const MetalRenderer&) = delete;

    bool initialize(SDL_Window* window);
    void shutdown();

    void beginFrame();
    void endFrame();

    // Returns an ImTextureID (void*) backed by an MTLTexture for Dear ImGui.
    void* updateVideoTexture(const uint8_t* bgraPixels, int width, int height);
    void clearVideoTexture();

    // Loads and caches a local JPEG/PNG poster file as an MTLTexture.
    void* getOrLoadPosterTexture(const std::string& localFilePath);
    void clearPosterCache();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mmc::platform
