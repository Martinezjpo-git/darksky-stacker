#include "stack_accumulator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace darksky {

static inline void sampleBilinear(const ImageF32& img, double x, double y, float& r, float& g, float& b, bool& inBounds) {
    if (x < 0.0 || y < 0.0 || x >= img.width - 1.0 || y >= img.height - 1.0) {
        inBounds = false;
        r = g = b = 0.0f;
        return;
    }
    inBounds = true;
    int x0 = static_cast<int>(x);
    int y0 = static_cast<int>(y);
    float fx = static_cast<float>(x - x0);
    float fy = static_cast<float>(y - y0);

    size_t i00 = (static_cast<size_t>(y0) * img.width + x0) * 3;
    size_t i10 = i00 + 3;
    size_t i01 = i00 + static_cast<size_t>(img.width) * 3;
    size_t i11 = i01 + 3;

    float w00 = (1.0f - fx) * (1.0f - fy);
    float w10 = fx * (1.0f - fy);
    float w01 = (1.0f - fx) * fy;
    float w11 = fx * fy;

    r = img.rgb[i00]     * w00 + img.rgb[i10]     * w10 + img.rgb[i01]     * w01 + img.rgb[i11]     * w11;
    g = img.rgb[i00 + 1] * w00 + img.rgb[i10 + 1] * w10 + img.rgb[i01 + 1] * w01 + img.rgb[i11 + 1] * w11;
    b = img.rgb[i00 + 2] * w00 + img.rgb[i10 + 2] * w10 + img.rgb[i01 + 2] * w01 + img.rgb[i11 + 2] * w11;
}

bool DiskCheckpointAccumulator::writeFloatFile(const std::string& path, const std::vector<float>& data) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size() * sizeof(float)));
    return ofs.good();
}

bool DiskCheckpointAccumulator::readFloatFile(const std::string& path, std::vector<float>& data, size_t expectedCount) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    data.resize(expectedCount);
    ifs.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(expectedCount * sizeof(float)));
    return ifs.good();
}

bool DiskCheckpointAccumulator::initOrResume(
    const std::string& workDir,
    int width,
    int height,
    StackMode mode,
    bool useSigmaClip,
    bool resumeExisting
) {
    mWorkDir = workDir;
    mWidth = width;
    mHeight = height;
    mMode = mode;
    mUseSigmaClip = useSigmaClip;

    const size_t px = static_cast<size_t>(width) * height;
    const size_t rgbCount = px * 3;

    if (!resumeExisting) {
        std::vector<float> zerosRgb(rgbCount, 0.0f);
        std::vector<float> zerosW(px, 0.0f);
        if (!writeFloatFile(mWorkDir + "/sky_sum.bin", zerosRgb)) return false;
        if (!writeFloatFile(mWorkDir + "/sky_w.bin", zerosW)) return false;
        if (mUseSigmaClip && mMode != StackMode::STAR_TRAILS) {
            if (!writeFloatFile(mWorkDir + "/sky_sq.bin", zerosRgb)) return false;
        }
        if (mMode == StackMode::FREEZE_GROUND) {
            if (!writeFloatFile(mWorkDir + "/gnd_sum.bin", zerosRgb)) return false;
            if (!writeFloatFile(mWorkDir + "/gnd_w.bin", zerosW)) return false;
        }
    }

    // Default sky mask to all sky if none loaded yet
    std::vector<float> existingMask;
    if (readFloatFile(mWorkDir + "/sky_mask.bin", existingMask, px)) {
        mSkyMask = std::move(existingMask);
    } else if (mSkyMask.size() != px) {
        mSkyMask.assign(px, 1.0f);
    }

    loadMasterDarkIfPresent();
    return true;
}

bool DiskCheckpointAccumulator::setSkyMask(const std::vector<float>& mask01, int maskW, int maskH, float featherRadiusPx) {
    if (mWidth <= 0 || mHeight <= 0 || maskW <= 0 || maskH <= 0) return false;
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    mSkyMask.resize(px);

    // Bilinear resize from UI mask resolution to full image resolution
    for (int y = 0; y < mHeight; ++y) {
        float sy = (static_cast<float>(y) / mHeight) * (maskH - 1);
        int y0 = std::clamp(static_cast<int>(sy), 0, maskH - 1);
        int y1 = std::min(y0 + 1, maskH - 1);
        float fy = sy - y0;
        for (int x = 0; x < mWidth; ++x) {
            float sx = (static_cast<float>(x) / mWidth) * (maskW - 1);
            int x0 = std::clamp(static_cast<int>(sx), 0, maskW - 1);
            int x1 = std::min(x0 + 1, maskW - 1);
            float fx = sx - x0;

            float v00 = mask01[static_cast<size_t>(y0) * maskW + x0];
            float v10 = mask01[static_cast<size_t>(y0) * maskW + x1];
            float v01 = mask01[static_cast<size_t>(y1) * maskW + x0];
            float v11 = mask01[static_cast<size_t>(y1) * maskW + x1];
            mSkyMask[static_cast<size_t>(y) * mWidth + x] =
                v00 * (1 - fx) * (1 - fy) + v10 * fx * (1 - fy) + v01 * (1 - fx) * fy + v11 * fx * fy;
        }
    }

    // Fast separable box-blur feathering for smooth horizon transition
    int rad = std::clamp(static_cast<int>(std::round(featherRadiusPx)), 0, 64);
    if (rad > 0) {
        std::vector<float> tmp(px, 0.0f);
        float invWin = 1.0f / (2 * rad + 1);
        // Horizontal
        for (int y = 0; y < mHeight; ++y) {
            size_t row = static_cast<size_t>(y) * mWidth;
            float acc = 0.0f;
            for (int k = -rad; k <= rad; ++k) acc += mSkyMask[row + std::clamp(k, 0, mWidth - 1)];
            for (int x = 0; x < mWidth; ++x) {
                tmp[row + x] = acc * invWin;
                acc += mSkyMask[row + std::min(x + rad + 1, mWidth - 1)] - mSkyMask[row + std::max(x - rad, 0)];
            }
        }
        // Vertical
        for (int x = 0; x < mWidth; ++x) {
            float acc = 0.0f;
            for (int k = -rad; k <= rad; ++k) acc += tmp[static_cast<size_t>(std::clamp(k, 0, mHeight - 1)) * mWidth + x];
            for (int y = 0; y < mHeight; ++y) {
                mSkyMask[static_cast<size_t>(y) * mWidth + x] = acc * invWin;
                acc += tmp[static_cast<size_t>(std::min(y + rad + 1, mHeight - 1)) * mWidth + x]
                     - tmp[static_cast<size_t>(std::max(y - rad, 0)) * mWidth + x];
            }
        }
    }

    return writeFloatFile(mWorkDir + "/sky_mask.bin", mSkyMask);
}

bool DiskCheckpointAccumulator::accumulateDarkFrame(const ImageF32& darkFrame) {
    if (darkFrame.width != mWidth || darkFrame.height != mHeight) return false;
    const size_t rgbCount = static_cast<size_t>(mWidth) * mHeight * 3;
    std::vector<float> darkSum;
    if (!readFloatFile(mWorkDir + "/dark_sum.bin", darkSum, rgbCount)) {
        darkSum.assign(rgbCount, 0.0f);
    }
    for (size_t i = 0; i < rgbCount; ++i) darkSum[i] += darkFrame.rgb[i];
    return writeFloatFile(mWorkDir + "/dark_sum.bin", darkSum);
}

bool DiskCheckpointAccumulator::finalizeMasterDark(int darkCount) {
    if (darkCount <= 0) return true;
    const size_t rgbCount = static_cast<size_t>(mWidth) * mHeight * 3;
    std::vector<float> darkSum;
    if (!readFloatFile(mWorkDir + "/dark_sum.bin", darkSum, rgbCount)) return false;
    float inv = 1.0f / darkCount;
    for (size_t i = 0; i < rgbCount; ++i) darkSum[i] *= inv;
    mMasterDark = darkSum;
    std::remove((mWorkDir + "/dark_sum.bin").c_str());
    return writeFloatFile(mWorkDir + "/master_dark.bin", mMasterDark);
}

bool DiskCheckpointAccumulator::loadMasterDarkIfPresent() {
    const size_t rgbCount = static_cast<size_t>(mWidth) * mHeight * 3;
    std::vector<float> d;
    if (readFloatFile(mWorkDir + "/master_dark.bin", d, rgbCount)) {
        mMasterDark = std::move(d);
        return true;
    }
    return false;
}

void DiskCheckpointAccumulator::subtractDarkInPlace(ImageF32& frame) const {
    if (mMasterDark.size() != frame.rgb.size()) return;
    for (size_t i = 0; i < frame.rgb.size(); ++i) {
        frame.rgb[i] = std::max(0.0f, frame.rgb[i] - mMasterDark[i]);
    }
}

bool DiskCheckpointAccumulator::accumulateFramePass1(const ImageF32& inputFrame, const Homography& targetToRef) {
    if (inputFrame.width != mWidth || inputFrame.height != mHeight) return false;

    // Optional dark calibration on a mutable copy only if master dark exists
    const ImageF32* framePtr = &inputFrame;
    ImageF32 calibrated;
    if (mMasterDark.size() == inputFrame.rgb.size()) {
        calibrated = inputFrame;
        subtractDarkInPlace(calibrated);
        framePtr = &calibrated;
    }
    const ImageF32& frame = *framePtr;

    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    const size_t rgbCount = px * 3;
    Homography refToTarget = targetToRef.inverse();
    if (!refToTarget.valid) refToTarget = Homography::identity();

    std::vector<float> skySum, skySq, skyW;
    if (!readFloatFile(mWorkDir + "/sky_sum.bin", skySum, rgbCount)) return false;
    if (!readFloatFile(mWorkDir + "/sky_w.bin", skyW, px)) return false;
    bool trackSq = (mUseSigmaClip && mMode != StackMode::STAR_TRAILS);
    if (trackSq && !readFloatFile(mWorkDir + "/sky_sq.bin", skySq, rgbCount)) return false;

    for (int y = 0; y < mHeight; ++y) {
        for (int x = 0; x < mWidth; ++x) {
            size_t pIdx = static_cast<size_t>(y) * mWidth + x;
            size_t cIdx = pIdx * 3;
            float r = 0, g = 0, b = 0;
            bool ok = true;

            if (mMode == StackMode::STAR_TRAILS) {
                r = frame.rgb[cIdx];
                g = frame.rgb[cIdx + 1];
                b = frame.rgb[cIdx + 2];
                // Lighten (max luminance) blend for crisp star trails
                float curLum = 0.2126f * skySum[cIdx] + 0.7152f * skySum[cIdx + 1] + 0.0722f * skySum[cIdx + 2];
                float newLum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                if (newLum > curLum || skyW[pIdx] == 0.0f) {
                    skySum[cIdx] = r;
                    skySum[cIdx + 1] = g;
                    skySum[cIdx + 2] = b;
                }
                skyW[pIdx] = 1.0f;
            } else {
                double sx, sy;
                refToTarget.apply(static_cast<double>(x), static_cast<double>(y), sx, sy);
                sampleBilinear(frame, sx, sy, r, g, b, ok);
                if (ok) {
                    skySum[cIdx]     += r;
                    skySum[cIdx + 1] += g;
                    skySum[cIdx + 2] += b;
                    skyW[pIdx]       += 1.0f;
                    if (trackSq) {
                        skySq[cIdx]     += r * r;
                        skySq[cIdx + 1] += g * g;
                        skySq[cIdx + 2] += b * b;
                    }
                }
            }
        }
    }

    if (!writeFloatFile(mWorkDir + "/sky_sum.bin", skySum)) return false;
    if (!writeFloatFile(mWorkDir + "/sky_w.bin", skyW)) return false;
    if (trackSq && !writeFloatFile(mWorkDir + "/sky_sq.bin", skySq)) return false;

    // Also accumulate unaligned (frozen) foreground for Freeze Ground mode
    if (mMode == StackMode::FREEZE_GROUND) {
        std::vector<float> gndSum, gndW;
        if (!readFloatFile(mWorkDir + "/gnd_sum.bin", gndSum, rgbCount)) return false;
        if (!readFloatFile(mWorkDir + "/gnd_w.bin", gndW, px)) return false;
        for (size_t i = 0; i < px; ++i) {
            if (mSkyMask[i] < 0.99f) {
                size_t c = i * 3;
                gndSum[c]     += frame.rgb[c];
                gndSum[c + 1] += frame.rgb[c + 1];
                gndSum[c + 2] += frame.rgb[c + 2];
                gndW[i]       += 1.0f;
            }
        }
        if (!writeFloatFile(mWorkDir + "/gnd_sum.bin", gndSum)) return false;
        if (!writeFloatFile(mWorkDir + "/gnd_w.bin", gndW)) return false;
    }

    return true;
}

bool DiskCheckpointAccumulator::beginSigmaPass2() {
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    const size_t rgbCount = px * 3;
    std::vector<float> skySum, skySq, skyW;
    if (!readFloatFile(mWorkDir + "/sky_sum.bin", skySum, rgbCount)) return false;
    if (!readFloatFile(mWorkDir + "/sky_sq.bin", skySq, rgbCount)) return false;
    if (!readFloatFile(mWorkDir + "/sky_w.bin", skyW, px)) return false;

    std::vector<float> mean(rgbCount, 0.0f);
    std::vector<float> stdDev(rgbCount, 0.0f);
    for (size_t i = 0; i < px; ++i) {
        float w = skyW[i];
        if (w < 1.0f) continue;
        float invW = 1.0f / w;
        for (int c = 0; c < 3; ++c) {
            size_t idx = i * 3 + c;
            float m = skySum[idx] * invW;
            float var = std::max(0.0f, skySq[idx] * invW - m * m);
            mean[idx] = m;
            stdDev[idx] = std::sqrt(var);
        }
    }

    if (!writeFloatFile(mWorkDir + "/p1_mean.bin", mean)) return false;
    if (!writeFloatFile(mWorkDir + "/p1_std.bin", stdDev)) return false;

    // Reset Pass 2 accumulators
    std::vector<float> zerosRgb(rgbCount, 0.0f);
    std::vector<float> zerosW(px, 0.0f);
    if (!writeFloatFile(mWorkDir + "/sky_p2_sum.bin", zerosRgb)) return false;
    if (!writeFloatFile(mWorkDir + "/sky_p2_w.bin", zerosW)) return false;
    return true;
}

bool DiskCheckpointAccumulator::accumulateFramePass2(const ImageF32& inputFrame, const Homography& targetToRef, float sigmaKappa) {
    if (inputFrame.width != mWidth || inputFrame.height != mHeight) return false;

    const ImageF32* framePtr = &inputFrame;
    ImageF32 calibrated;
    if (mMasterDark.size() == inputFrame.rgb.size()) {
        calibrated = inputFrame;
        subtractDarkInPlace(calibrated);
        framePtr = &calibrated;
    }
    const ImageF32& frame = *framePtr;

    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    const size_t rgbCount = px * 3;
    Homography refToTarget = targetToRef.inverse();
    if (!refToTarget.valid) refToTarget = Homography::identity();

    std::vector<float> mean, stdDev, p2Sum, p2W;
    if (!readFloatFile(mWorkDir + "/p1_mean.bin", mean, rgbCount)) return false;
    if (!readFloatFile(mWorkDir + "/p1_std.bin", stdDev, rgbCount)) return false;
    if (!readFloatFile(mWorkDir + "/sky_p2_sum.bin", p2Sum, rgbCount)) return false;
    if (!readFloatFile(mWorkDir + "/sky_p2_w.bin", p2W, px)) return false;

    for (int y = 0; y < mHeight; ++y) {
        for (int x = 0; x < mWidth; ++x) {
            double sx, sy;
            refToTarget.apply(static_cast<double>(x), static_cast<double>(y), sx, sy);
            float r, g, b;
            bool ok = false;
            sampleBilinear(frame, sx, sy, r, g, b, ok);
            if (!ok) continue;

            size_t pIdx = static_cast<size_t>(y) * mWidth + x;
            size_t cIdx = pIdx * 3;
            // Reject pixel if any channel deviates > kappa * stdDev (airplanes, satellites, meteors)
            float tr = std::max(stdDev[cIdx] * sigmaKappa, 0.004f);
            float tg = std::max(stdDev[cIdx + 1] * sigmaKappa, 0.004f);
            float tb = std::max(stdDev[cIdx + 2] * sigmaKappa, 0.004f);
            if (std::abs(r - mean[cIdx]) <= tr &&
                std::abs(g - mean[cIdx + 1]) <= tg &&
                std::abs(b - mean[cIdx + 2]) <= tb) {
                p2Sum[cIdx]     += r;
                p2Sum[cIdx + 1] += g;
                p2Sum[cIdx + 2] += b;
                p2W[pIdx]       += 1.0f;
            }
        }
    }

    if (!writeFloatFile(mWorkDir + "/sky_p2_sum.bin", p2Sum)) return false;
    if (!writeFloatFile(mWorkDir + "/sky_p2_w.bin", p2W)) return false;
    return true;
}

bool DiskCheckpointAccumulator::finalizeToLinearImage(bool usedSigmaPass2, ImageF32& outLinear) {
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    const size_t rgbCount = px * 3;

    std::vector<float> skySum, skyW, fallbackMean;
    if (usedSigmaPass2) {
        if (!readFloatFile(mWorkDir + "/sky_p2_sum.bin", skySum, rgbCount)) return false;
        if (!readFloatFile(mWorkDir + "/sky_p2_w.bin", skyW, px)) return false;
        readFloatFile(mWorkDir + "/p1_mean.bin", fallbackMean, rgbCount);
    } else {
        if (!readFloatFile(mWorkDir + "/sky_sum.bin", skySum, rgbCount)) return false;
        if (!readFloatFile(mWorkDir + "/sky_w.bin", skyW, px)) return false;
    }

    std::vector<float> gndSum, gndW;
    bool hasGround = (mMode == StackMode::FREEZE_GROUND) &&
                     readFloatFile(mWorkDir + "/gnd_sum.bin", gndSum, rgbCount) &&
                     readFloatFile(mWorkDir + "/gnd_w.bin", gndW, px);

    outLinear.width = mWidth;
    outLinear.height = mHeight;
    outLinear.rgb.resize(rgbCount, 0.0f);

    for (size_t i = 0; i < px; ++i) {
        size_t c = i * 3;
        float sr = 0, sg = 0, sb = 0;
        if (skyW[i] > 0.0f) {
            float inv = 1.0f / skyW[i];
            sr = skySum[c] * inv;
            sg = skySum[c + 1] * inv;
            sb = skySum[c + 2] * inv;
        } else if (!fallbackMean.empty()) {
            sr = fallbackMean[c];
            sg = fallbackMean[c + 1];
            sb = fallbackMean[c + 2];
        }

        if (hasGround && gndW[i] > 0.0f) {
            float invG = 1.0f / gndW[i];
            float gr = gndSum[c] * invG;
            float gg = gndSum[c + 1] * invG;
            float gb = gndSum[c + 2] * invG;
            float alpha = std::clamp(mSkyMask[i], 0.0f, 1.0f);
            outLinear.rgb[c]     = sr * alpha + gr * (1.0f - alpha);
            outLinear.rgb[c + 1] = sg * alpha + gg * (1.0f - alpha);
            outLinear.rgb[c + 2] = sb * alpha + gb * (1.0f - alpha);
        } else {
            outLinear.rgb[c]     = sr;
            outLinear.rgb[c + 1] = sg;
            outLinear.rgb[c + 2] = sb;
        }
    }

    // Save linear result to disk for instant non-destructive Dark Sky Editing Suite reopening
    std::ofstream ofs(mWorkDir + "/stacked_linear.bin", std::ios::binary | std::ios::trunc);
    if (ofs) {
        ofs.write(reinterpret_cast<const char*>(&mWidth), sizeof(int));
        ofs.write(reinterpret_cast<const char*>(&mHeight), sizeof(int));
        ofs.write(reinterpret_cast<const char*>(outLinear.rgb.data()), static_cast<std::streamsize>(rgbCount * sizeof(float)));
    }
    return true;
}

} // namespace darksky
