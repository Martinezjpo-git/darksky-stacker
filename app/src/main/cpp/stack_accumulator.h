#pragma once

#include "image_types.h"
#include <string>
#include <vector>

namespace darksky {

// High-speed in-RAM streaming accumulator with periodic & pause-triggered disk checkpoints,
// Adreno 750 Vulkan Compute GPU acceleration, and 6-core ARM64 NEON CPU fallback.
class DiskCheckpointAccumulator {
public:
    bool initOrResume(
        const std::string& workDir,
        int width,
        int height,
        StackMode mode,
        bool useSigmaClip,
        bool resumeExisting
    );

    bool accumulateDarkFrame(const ImageF32& darkFrame);
    bool finalizeMasterDark(int darkCount);
    bool loadMasterDarkIfPresent();

    bool setSkyMask(const std::vector<float>& mask01, int maskW, int maskH, float featherRadiusPx);

    // Pass 1: warp & accumulate directly in RAM (GPU Vulkan -> 6-core NEON CPU fallback)
    bool accumulateFramePass1(const ImageF32& frame, const Homography& targetToRef);

    // Prepare Pass 2 (computes mean & stdDev from Pass 1, allocates Pass 2 accumulators)
    bool beginSigmaPass2();

    // Pass 2: sigma-clipping warp & accumulate in RAM (GPU Vulkan -> 6-core NEON CPU fallback)
    bool accumulateFramePass2(const ImageF32& frame, const Homography& targetToRef, float sigmaKappa);

    // Flush active in-RAM buffers to disk checkpoint files (called every N frames & on Pause/Thermal Pause)
    bool flushCheckpoint(bool inPass2);

    // Finalize stacked linear float32 image and save workDir/stacked_linear.bin
    bool finalizeToLinearImage(bool usedSigmaPass2, ImageF32& outLinear);

    int width() const { return mWidth; }
    int height() const { return mHeight; }
    const std::vector<float>& skyMask() const { return mSkyMask; }

private:
    bool writeFloatFile(const std::string& path, const std::vector<float>& data);
    bool readFloatFile(const std::string& path, std::vector<float>& data, size_t expectedCount);
    void subtractDarkInPlace(ImageF32& frame) const;

    std::string mWorkDir;
    int mWidth = 0;
    int mHeight = 0;
    StackMode mMode = StackMode::FREEZE_GROUND;
    bool mUseSigmaClip = true;
    bool mDirtyPass1 = false;
    bool mDirtyPass2 = false;

    // Persistent in-RAM buffers (eliminates 1.8-3.7 GB/frame flash I/O thrashing!)
    std::vector<float> mSkySum;
    std::vector<float> mSkySq;
    std::vector<float> mSkyW;
    std::vector<float> mGndSum;
    std::vector<float> mGndW;

    std::vector<float> mP1Mean;
    std::vector<float> mP1Std;
    std::vector<float> mP2Sum;
    std::vector<float> mP2W;

    std::vector<float> mSkyMask;    // size = W*H (1 = sky, 0 = ground)
    std::vector<float> mMasterDark; // optional, size = W*H*3
};

} // namespace darksky
