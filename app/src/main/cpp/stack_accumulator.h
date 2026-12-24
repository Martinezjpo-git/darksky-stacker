#pragma once

#include "image_types.h"
#include <string>
#include <vector>

namespace darksky {

// Streams frames into RAM accumulators. Pass 1 gathers count, sum and sum of squares per pixel; the
// optional pass 2 re-reads the frames and keeps only samples consistent with the others at that pixel.
class StackAccumulator {
public:
    // Allocates a fresh stack, or with resume=true restores the newest checkpoint in workDir.
    bool initOrResume(const std::string& workDir, int width, int height, StackMode mode, bool useSigmaClip, bool resume);

    // grid: 0 = ground .. 255 = sky. Upsampled to the frame, feathered, and saved for the editor.
    bool setSkyMask(const MaskMap& grid, float featherPx);
    const MaskMap& maskGrid() const { return mMaskGrid; }

    // Calibration: add all darks and finalise, then the same with flats. Every light is corrected as it is decoded.
    bool accumulateCalibration(const Frame& frame);
    bool finalizeMasterDark();
    bool finalizeMasterFlat(); // false when the flats are too dark or burnt out to use
    void calibrate(Frame& frame) const; // thread-safe

    // Sky level of the reference frame, used as the zero point of the sums and to even out
    // brightness drift between frames.
    void setReferenceSky(const float sky[3]);

    // targetToRef from alignStars; frameSky is the frame's own sky level (nullptr = no levelling).
    bool accumulatePass1(const Frame& frame, const Homography& targetToRef, const float* frameSky);
    bool beginPass2();
    bool accumulatePass2(const Frame& frame, const Homography& targetToRef, const float* frameSky, float kappa);
    bool inPass2() const { return mPass2; }

    // Writes all state plus the caller's own state string as one file that replaces the previous
    // checkpoint atomically, so the pixels and the list of finished frames can never disagree.
    bool writeCheckpoint(const std::string& state);
    static std::string readCheckpointState(const std::string& workDir);
    static void deleteCheckpoints(const std::string& workDir);

    // Resolves sky and ground into workDir/stacked_linear.bin (int32 w, h, then float RGB).
    bool finalizeToFile() const;

    // Downsampled, auto-stretched view of the stack so far.
    bool renderLive(int maxDim, std::vector<uint32_t>& argb, int& outW, int& outH) const;

    int width() const { return mWidth; }
    int height() const { return mHeight; }

private:
    void resolveRow(int y, float* rgb) const;
    void buildMaskPixels();
    bool loadPass(const std::string& path, bool pass2);

    template <typename Kernel>
    void warpRows(const Frame& frame, const Homography& refToTarget, const float* frameSky, bool gateBySourceMask, const Kernel& kernel);

    std::string mWorkDir;
    int mWidth = 0;
    int mHeight = 0;
    StackMode mMode = StackMode::FREEZE_GROUND;
    bool mUseSigmaClip = true;
    bool mPass2 = false;
    float mPivot[3] = {0, 0, 0};
    float mVarFloor = 0.0f;

    // Pass 1. In pass 2 the first two are converted in place to mean and variance.
    Buffer<float> mSum;
    Buffer<float> mSq;
    Buffer<uint16_t> mCount;
    // Foreground, unaligned
    Buffer<float> mGroundSum;
    Buffer<uint16_t> mGroundCount;
    // Pass 2
    Buffer<float> mKeptSum;
    Buffer<uint16_t> mKeptCount;

    MaskMap mMaskGrid;        // feathered, coarse
    Buffer<uint8_t> mMask;    // feathered, one byte per pixel
    std::vector<uint8_t> mMaskTiles; // per 16x16 tile: 0 = all ground, 1 = mixed, 2 = all sky
    int mTilesX = 0;
    static constexpr float kFlatUnit = 8000.0f; // stored gain of 1
    Buffer<float> mCalSum;
    int mCalFrames = 0;
    Buffer<uint16_t> mMasterDark;
    Buffer<uint16_t> mFlatGain;
    std::vector<float> mKappaSq; // squared rejection threshold by sample count
    float mKappaFor = -1.0f;
};

// Decoded-frame cache on disk: pass 2 can read frames back instead of decoding the RAW files again.
bool saveFrameCache(const std::string& path, const Frame& frame, const float sky[3]);
bool loadFrameCache(const std::string& path, Frame& frame, float sky[3]);

} // namespace darksky
