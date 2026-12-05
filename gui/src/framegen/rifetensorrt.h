#pragma once
#include "rifeframes.h"

// RIFE through NVIDIA TensorRT for RTX on CUDA, in personal Windows builds made with its SDK. It takes the
// same pictures as the ncnn path and does the same conversions, in CUDA kernels instead of Vulkan shaders.
class RifeTensorRt {
public:
    // Null when the SDK's DLLs, an NVIDIA GPU or directory/rife.onnx is missing.
    static std::unique_ptr<RifeTensorRt> load(const std::string& model, const std::string& directory);
    ~RifeTensorRt();
    // Pictures are moved by (shiftX, shiftY) between a and b before the network sees them, as in
    // RifeFrames. timing, when given, collects each stage after waiting for the GPU.
    bool interpolate(const VideoFrameRef& a, const VideoFrameRef& b, int multiplier, int shiftX, int shiftY, float kr,
                     float kb, std::vector<VideoFrameRef>& out, const GeneratedFrameReady& ready,
                     RifeFrames::Timing* timing);

private:
    RifeTensorRt();
    struct Impl;
    std::unique_ptr<Impl> d;
};
