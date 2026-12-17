#pragma once

#include "image_types.h"
#include <string>
#include <vector>

namespace darksky {

// Disk-backed streaming accumulator that supports constant-RAM stacking of hundreds of 42MP frames
// and lossless Pause/Resume across app restarts or reboots.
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

    // Accumulate a dark frame into master_dark.bin (streaming average)
    bool accumulateDarkFrame(const ImageF32& darkFrame);
    bool finalizeMasterDark(int darkCount);
    bool loadMasterDarkIfPresent();

    // Load user's sky mask (0.0 = ground, 1.0 = sky), resized & feathered to (width, height)
    bool setSkyMask(const std::vector<float>& mask01, int maskW, int maskH, float featherRadiusPx);

    // Pass 1: accumulate frame (Mean / Sigma Pass 1 / Star Trails) and flush checkpoint to disk
    bool accumulateFramePass1(const ImageF32& frame, const Homography& targetToRef);

    // Prepare Pass 2 (for 2-pass Sigma Clipping): computes mean & stdDev from Pass 1, resets Pass 2 accum
    bool beginSigmaPass2();

    // Pass 2: accumulate only pixels within kappa * stdDev of Pass 1 mean
    bool accumulateFramePass2(const ImageF32& frame, const Homography& targetToRef, float sigmaKappa);

    // Finalize stacked linear float32 image (blending sky + frozen ground if FREEZE_GROUND)
    // and write linear result to workDir/stacked_linear.bin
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

    std::vector<float> mSkyMask;    // size = W*H (1 = sky, 0 = ground)
    std::vector<float> mMasterDark; // optional, size = W*H*3
};

} // namespace darksky
