#pragma once
#include <libplacebo/vulkan.h>
#include <memory>
#include <vector>

// NVIDIA RTX Video Super Resolution on libplacebo's Vulkan device. Built only when the
// RTX Video SDK is present, because its license does not allow it under the AGPL.
class RtxVideo {
public:
    // Device extensions NGX needs, to be requested as optional extensions.
    static std::vector<const char*> deviceExtensions();
    // Whether the device was created with those extensions; NGX can still decline at startup.
    static bool supports(pl_vulkan vk);

    explicit RtxVideo(pl_vulkan vk);
    ~RtxVideo();
    bool available() const;
    // Upscales, sharpens and deblocks an SDR RGBA8 picture into a larger RGBA8 texture.
    // `quality` ranges from 1 (fastest) to 4 (best).
    bool upscale(pl_tex input, pl_tex output, int quality);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
