#pragma once

#include "image_types.h"
#include <cstddef>
#include <vector>

namespace darksky {

// Adreno 750 / Android Vulkan Compute backend for GPU-accelerated projective warping,
// bilinear sampling, and Pass 1 / Pass 2 sigma-clipping accumulation.
// Automatically falls back to multi-core ARM64 NEON CPU if Vulkan or buffer range is unavailable.
class VulkanComputeAccelerator {
public:
    static VulkanComputeAccelerator& instance();

    bool isAvailable() const { return mReady; }
    const char* deviceName() const { return mDeviceName.c_str(); }

    // GPU Pass 1 warp + accumulate directly on unified memory buffers
    bool runPass1(
        const ImageF32& frame,
        const Homography& refToTarget,
        StackMode mode,
        bool trackSq,
        std::vector<float>& skySum,
        std::vector<float>& skySq,
        std::vector<float>& skyW
    );

    // GPU Pass 2 sigma-clipping warp + accumulate
    bool runPass2(
        const ImageF32& frame,
        const Homography& refToTarget,
        float sigmaKappa,
        const std::vector<float>& p1Mean,
        const std::vector<float>& p1Std,
        std::vector<float>& p2Sum,
        std::vector<float>& p2W
    );

private:
    VulkanComputeAccelerator();
    ~VulkanComputeAccelerator();

    bool initVulkan();
    void shutdown();

    struct Impl;
    Impl* mImpl = nullptr;
    bool mReady = false;
    std::string mDeviceName = "CPU Fallback";
};

} // namespace darksky
