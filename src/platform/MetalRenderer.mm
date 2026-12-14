#import "MetalRenderer.hpp"

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include <SDL.h>
#include <SDL_metal.h>

#include "imgui.h"
#include "imgui_impl_metal.h"
#include "imgui_impl_sdl2.h"

#include <unordered_map>
#include <unordered_set>

namespace mmc::platform {

struct MetalRenderer::Impl {
    SDL_Window* window = nullptr;
    SDL_MetalView metalView = nullptr;
    CAMetalLayer* layer = nil;
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> commandQueue = nil;
    MTKTextureLoader* textureLoader = nil;

    id<MTLTexture> videoTexture = nil;
    int videoWidth = 0;
    int videoHeight = 0;

    std::unordered_map<std::string, id<MTLTexture>> posterCache;
    std::unordered_set<std::string> failedPosters;
    NSMutableArray<id<MTLTexture>>* retiredTextures = nil;

    // Per-frame transient state
    id<CAMetalDrawable> currentDrawable = nil;
    id<MTLCommandBuffer> currentCommandBuffer = nil;
    id<MTLRenderCommandEncoder> currentEncoder = nil;
    MTLRenderPassDescriptor* renderPassDescriptor = nil;
    bool initialized = false;
};

MetalRenderer::MetalRenderer() : impl_(std::make_unique<Impl>()) {}

MetalRenderer::~MetalRenderer() {
    shutdown();
}

bool MetalRenderer::initialize(SDL_Window* window) {
    @autoreleasepool {
        impl_->window = window;
        impl_->device = MTLCreateSystemDefaultDevice();
        if (!impl_->device) {
            return false;
        }

        impl_->commandQueue = [impl_->device newCommandQueue];
        if (!impl_->commandQueue) {
            return false;
        }

        impl_->metalView = SDL_Metal_CreateView(window);
        if (!impl_->metalView) {
            return false;
        }

        impl_->layer = (__bridge CAMetalLayer*)SDL_Metal_GetLayer(impl_->metalView);
        if (!impl_->layer) {
            return false;
        }

        impl_->layer.device = impl_->device;
        impl_->layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        impl_->layer.framebufferOnly = YES;

        impl_->textureLoader = [[MTKTextureLoader alloc] initWithDevice:impl_->device];
        impl_->renderPassDescriptor = [MTLRenderPassDescriptor new];
        impl_->retiredTextures = [NSMutableArray array];

        if (!ImGui_ImplSDL2_InitForMetal(window)) {
            return false;
        }
        if (!ImGui_ImplMetal_Init(impl_->device)) {
            ImGui_ImplSDL2_Shutdown();
            return false;
        }

        impl_->initialized = true;
        return true;
    }
}

void MetalRenderer::shutdown() {
    if (!impl_ || !impl_->initialized) {
        return;
    }
    @autoreleasepool {
        impl_->posterCache.clear();
        impl_->failedPosters.clear();
        [impl_->retiredTextures removeAllObjects];
        impl_->retiredTextures = nil;
        impl_->videoTexture = nil;
        impl_->textureLoader = nil;
        impl_->renderPassDescriptor = nil;
        impl_->currentEncoder = nil;
        impl_->currentCommandBuffer = nil;
        impl_->currentDrawable = nil;

        ImGui_ImplMetal_Shutdown();
        ImGui_ImplSDL2_Shutdown();

        if (impl_->metalView) {
            SDL_Metal_DestroyView(impl_->metalView);
            impl_->metalView = nullptr;
        }
        impl_->layer = nil;
        impl_->commandQueue = nil;
        impl_->device = nil;
        impl_->initialized = false;
    }
}

void MetalRenderer::beginFrame() {
    @autoreleasepool {
        int width = 0;
        int height = 0;
        SDL_Metal_GetDrawableSize(impl_->window, &width, &height);
        if (width <= 0) width = 1;
        if (height <= 0) height = 1;

        impl_->layer.drawableSize = CGSizeMake(width, height);
        impl_->currentDrawable = [impl_->layer nextDrawable];
        if (!impl_->currentDrawable) {
            ImGui_ImplSDL2_NewFrame();
            ImGui::NewFrame();
            return;
        }

        impl_->currentCommandBuffer = [impl_->commandQueue commandBuffer];

        auto* colorAtt = impl_->renderPassDescriptor.colorAttachments[0];
        colorAtt.texture = impl_->currentDrawable.texture;
        colorAtt.loadAction = MTLLoadActionClear;
        colorAtt.storeAction = MTLStoreActionStore;
        colorAtt.clearColor = MTLClearColorMake(0.06, 0.07, 0.09, 1.0);

        ImGui_ImplMetal_NewFrame(impl_->renderPassDescriptor);
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
    }
}

void MetalRenderer::endFrame() {
    @autoreleasepool {
        ImGui::Render();
        ImDrawData* drawData = ImGui::GetDrawData();

        if (impl_->currentDrawable && impl_->currentCommandBuffer) {
            impl_->currentEncoder =
                [impl_->currentCommandBuffer
                    renderCommandEncoderWithDescriptor:impl_->renderPassDescriptor];
            if (impl_->currentEncoder) {
                [impl_->currentEncoder pushDebugGroup:@"MacMediaCenter ImGui"];
                ImGui_ImplMetal_RenderDrawData(drawData,
                                               impl_->currentCommandBuffer,
                                               impl_->currentEncoder);
                [impl_->currentEncoder popDebugGroup];
                [impl_->currentEncoder endEncoding];
            }
            [impl_->currentCommandBuffer presentDrawable:impl_->currentDrawable];
            if (impl_->retiredTextures.count > 0) {
                NSArray<id<MTLTexture>>* batch = [impl_->retiredTextures copy];
                [impl_->retiredTextures removeAllObjects];
                [impl_->currentCommandBuffer
                    addCompletedHandler:^(id<MTLCommandBuffer> cb) {
                      (void)cb;
                      (void)batch;
                    }];
            }
            [impl_->currentCommandBuffer commit];
        } else if (impl_->retiredTextures.count > 0) {
            [impl_->retiredTextures removeAllObjects];
        }

        ImGuiIO& io = ImGui::GetIO();
        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
            ImGui::UpdatePlatformWindows();
            ImGui::RenderPlatformWindowsDefault();
        }

        impl_->currentEncoder = nil;
        impl_->currentCommandBuffer = nil;
        impl_->currentDrawable = nil;
    }
}

void* MetalRenderer::updateVideoTexture(const uint8_t* bgraPixels,
                                          int width,
                                          int height) {
    if (!bgraPixels || width <= 0 || height <= 0 || !impl_->device) {
        return (__bridge void*)impl_->videoTexture;
    }

    @autoreleasepool {
        if (!impl_->videoTexture || impl_->videoWidth != width ||
            impl_->videoHeight != height) {
            if (impl_->videoTexture && impl_->retiredTextures) {
                [impl_->retiredTextures addObject:impl_->videoTexture];
            }
            MTLTextureDescriptor* desc = [MTLTextureDescriptor
                texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                             width:static_cast<NSUInteger>(width)
                                            height:static_cast<NSUInteger>(height)
                                         mipmapped:NO];
            desc.usage = MTLTextureUsageShaderRead;
            desc.storageMode = impl_->device.hasUnifiedMemory
                                   ? MTLStorageModeShared
                                   : MTLStorageModeManaged;

            impl_->videoTexture = [impl_->device newTextureWithDescriptor:desc];
            impl_->videoWidth = width;
            impl_->videoHeight = height;
        }

        if (!impl_->videoTexture) {
            return nullptr;
        }

        MTLRegion region = MTLRegionMake2D(0, 0,
                                           static_cast<NSUInteger>(width),
                                           static_cast<NSUInteger>(height));
        [impl_->videoTexture replaceRegion:region
                               mipmapLevel:0
                                 withBytes:bgraPixels
                               bytesPerRow:static_cast<NSUInteger>(width) * 4];
        return (__bridge void*)impl_->videoTexture;
    }
}

void MetalRenderer::clearVideoTexture() {
    if (impl_->videoTexture && impl_->retiredTextures) {
        [impl_->retiredTextures addObject:impl_->videoTexture];
    }
    impl_->videoTexture = nil;
    impl_->videoWidth = 0;
    impl_->videoHeight = 0;
}

void* MetalRenderer::getOrLoadPosterTexture(const std::string& localFilePath) {
    if (localFilePath.empty() || !impl_->textureLoader) {
        return nullptr;
    }

    auto it = impl_->posterCache.find(localFilePath);
    if (it != impl_->posterCache.end()) {
        return (__bridge void*)it->second;
    }
    if (impl_->failedPosters.find(localFilePath) != impl_->failedPosters.end()) {
        return nullptr;
    }

    @autoreleasepool {
        NSString* path = [[NSString alloc] initWithBytes:localFilePath.data()
                                                  length:localFilePath.size()
                                                encoding:NSUTF8StringEncoding];
        if (!path || ![[NSFileManager defaultManager] fileExistsAtPath:path]) {
            impl_->failedPosters.insert(localFilePath);
            return nullptr;
        }

        NSURL* url = [NSURL fileURLWithPath:path];
        NSDictionary* options = @{
            MTKTextureLoaderOptionSRGB : @NO,
            MTKTextureLoaderOptionTextureUsage : @(MTLTextureUsageShaderRead),
            MTKTextureLoaderOptionTextureStorageMode :
                @(impl_->device.hasUnifiedMemory ? MTLStorageModeShared
                                                 : MTLStorageModePrivate),
        };

        NSError* err = nil;
        id<MTLTexture> tex = [impl_->textureLoader newTextureWithContentsOfURL:url
                                                                       options:options
                                                                         error:&err];
        if (!tex || err) {
            impl_->failedPosters.insert(localFilePath);
            return nullptr;
        }

        impl_->posterCache.emplace(localFilePath, tex);
        return (__bridge void*)tex;
    }
}

void MetalRenderer::clearPosterCache() {
    if (impl_->retiredTextures) {
        for (const auto& kv : impl_->posterCache) {
            if (kv.second) {
                [impl_->retiredTextures addObject:kv.second];
            }
        }
    }
    impl_->posterCache.clear();
    impl_->failedPosters.clear();
}

} // namespace mmc::platform
