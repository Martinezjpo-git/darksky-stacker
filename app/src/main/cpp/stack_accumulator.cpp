#include "stack_accumulator.h"
#include "parallel_pool.h"
#include "vulkan_compute.h"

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
    if (data.empty()) return true;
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
    mDirtyPass1 = false;
    mDirtyPass2 = false;

    const size_t px = static_cast<size_t>(width) * height;
    const size_t rgbCount = px * 3;
    bool trackSq = (mUseSigmaClip && mMode != StackMode::STAR_TRAILS);

    if (resumeExisting) {
        if (!readFloatFile(mWorkDir + "/sky_sum.bin", mSkySum, rgbCount)) mSkySum.assign(rgbCount, 0.0f);
        if (!readFloatFile(mWorkDir + "/sky_w.bin", mSkyW, px)) mSkyW.assign(px, 0.0f);
        if (trackSq) {
            if (!readFloatFile(mWorkDir + "/sky_sq.bin", mSkySq, rgbCount)) mSkySq.assign(rgbCount, 0.0f);
        } else {
            mSkySq.clear();
        }
        if (mMode == StackMode::FREEZE_GROUND) {
            if (!readFloatFile(mWorkDir + "/gnd_sum.bin", mGndSum, rgbCount)) mGndSum.assign(rgbCount, 0.0f);
            if (!readFloatFile(mWorkDir + "/gnd_w.bin", mGndW, px)) mGndW.assign(px, 0.0f);
        } else {
            mGndSum.clear(); mGndW.clear();
        }
        // Reload Pass 2 state if resuming mid-Pass-2
        readFloatFile(mWorkDir + "/p1_mean.bin", mP1Mean, rgbCount);
        readFloatFile(mWorkDir + "/p1_std.bin", mP1Std, rgbCount);
        readFloatFile(mWorkDir + "/sky_p2_sum.bin", mP2Sum, rgbCount);
        readFloatFile(mWorkDir + "/sky_p2_w.bin", mP2W, px);
    } else {
        mSkySum.assign(rgbCount, 0.0f);
        mSkyW.assign(px, 0.0f);
        if (trackSq) mSkySq.assign(rgbCount, 0.0f); else mSkySq.clear();
        if (mMode == StackMode::FREEZE_GROUND) {
            mGndSum.assign(rgbCount, 0.0f);
            mGndW.assign(px, 0.0f);
        } else {
            mGndSum.clear(); mGndW.clear();
        }
        mP1Mean.clear(); mP1Std.clear(); mP2Sum.clear(); mP2W.clear();
    }

    std::vector<float> existingMask;
    if (readFloatFile(mWorkDir + "/sky_mask.bin", existingMask, px)) {
        mSkyMask = std::move(existingMask);
    } else if (mSkyMask.size() != px) {
        mSkyMask.assign(px, 1.0f);
    }

    loadMasterDarkIfPresent();
    return true;
}

bool DiskCheckpointAccumulator::flushCheckpoint(bool inPass2) {
    bool ok = true;
    if (mDirtyPass1) {
        ok = ok && writeFloatFile(mWorkDir + "/sky_sum.bin", mSkySum);
        ok = ok && writeFloatFile(mWorkDir + "/sky_w.bin", mSkyW);
        if (!mSkySq.empty()) ok = ok && writeFloatFile(mWorkDir + "/sky_sq.bin", mSkySq);
        if (!mGndSum.empty()) {
            ok = ok && writeFloatFile(mWorkDir + "/gnd_sum.bin", mGndSum);
            ok = ok && writeFloatFile(mWorkDir + "/gnd_w.bin", mGndW);
        }
        mDirtyPass1 = false;
    }
    if (inPass2 && mDirtyPass2) {
        ok = ok && writeFloatFile(mWorkDir + "/sky_p2_sum.bin", mP2Sum);
        ok = ok && writeFloatFile(mWorkDir + "/sky_p2_w.bin", mP2W);
        mDirtyPass2 = false;
    }
    return ok;
}

bool DiskCheckpointAccumulator::setSkyMask(const std::vector<float>& mask01, int maskW, int maskH, float featherRadiusPx) {
    if (mWidth <= 0 || mHeight <= 0 || maskW <= 0 || maskH <= 0) return false;
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    mSkyMask.resize(px);

    parallelForRows(mHeight, [&](int y0Row, int y1Row) {
        for (int y = y0Row; y < y1Row; ++y) {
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
    });

    int rad = std::clamp(static_cast<int>(std::round(featherRadiusPx)), 0, 64);
    if (rad > 0) {
        std::vector<float> tmp(px, 0.0f);
        float invWin = 1.0f / (2 * rad + 1);
        parallelForRows(mHeight, [&](int y0Row, int y1Row) {
            for (int y = y0Row; y < y1Row; ++y) {
                size_t row = static_cast<size_t>(y) * mWidth;
                float acc = 0.0f;
                for (int k = -rad; k <= rad; ++k) acc += mSkyMask[row + std::clamp(k, 0, mWidth - 1)];
                for (int x = 0; x < mWidth; ++x) {
                    tmp[row + x] = acc * invWin;
                    acc += mSkyMask[row + std::min(x + rad + 1, mWidth - 1)] - mSkyMask[row + std::max(x - rad, 0)];
                }
            }
        });
        ParallelPool::instance().parallelFor(0, mWidth, [&](int x0Col, int x1Col) {
            for (int x = x0Col; x < x1Col; ++x) {
                float acc = 0.0f;
                for (int k = -rad; k <= rad; ++k) acc += tmp[static_cast<size_t>(std::clamp(k, 0, mHeight - 1)) * mWidth + x];
                for (int y = 0; y < mHeight; ++y) {
                    mSkyMask[static_cast<size_t>(y) * mWidth + x] = acc * invWin;
                    acc += tmp[static_cast<size_t>(std::min(y + rad + 1, mHeight - 1)) * mWidth + x]
                         - tmp[static_cast<size_t>(std::max(y - rad, 0)) * mWidth + x];
                }
            }
        }, 32);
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
    parallelForRows(mHeight, [&](int y0, int y1) {
        size_t b = static_cast<size_t>(y0) * mWidth * 3;
        size_t e = static_cast<size_t>(y1) * mWidth * 3;
        for (size_t i = b; i < e; ++i) darkSum[i] += darkFrame.rgb[i];
    });
    return writeFloatFile(mWorkDir + "/dark_sum.bin", darkSum);
}

bool DiskCheckpointAccumulator::finalizeMasterDark(int darkCount) {
    if (darkCount <= 0) return true;
    const size_t rgbCount = static_cast<size_t>(mWidth) * mHeight * 3;
    std::vector<float> darkSum;
    if (!readFloatFile(mWorkDir + "/dark_sum.bin", darkSum, rgbCount)) return false;
    float inv = 1.0f / darkCount;
    parallelForRows(mHeight, [&](int y0, int y1) {
        size_t b = static_cast<size_t>(y0) * mWidth * 3;
        size_t e = static_cast<size_t>(y1) * mWidth * 3;
        for (size_t i = b; i < e; ++i) darkSum[i] *= inv;
    });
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
    parallelForRows(mHeight, [&](int y0, int y1) {
        size_t b = static_cast<size_t>(y0) * mWidth * 3;
        size_t e = static_cast<size_t>(y1) * mWidth * 3;
        for (size_t i = b; i < e; ++i) {
            frame.rgb[i] = std::max(0.0f, frame.rgb[i] - mMasterDark[i]);
        }
    });
}

bool DiskCheckpointAccumulator::accumulateFramePass1(const ImageF32& inputFrame, const Homography& targetToRef) {
    if (inputFrame.width != mWidth || inputFrame.height != mHeight) return false;

    const ImageF32* framePtr = &inputFrame;
    ImageF32 calibrated;
    if (mMasterDark.size() == inputFrame.rgb.size()) {
        calibrated = inputFrame;
        subtractDarkInPlace(calibrated);
        framePtr = &calibrated;
    }
    const ImageF32& frame = *framePtr;

    Homography refToTarget = targetToRef.inverse();
    if (!refToTarget.valid) refToTarget = Homography::identity();
    bool trackSq = !mSkySq.empty();

    // Try Adreno 750 Vulkan Compute GPU first; fallback to 6-core ARM64 NEON CPU automatically
    bool ranOnGpu = VulkanComputeAccelerator::instance().runPass1(
        frame, refToTarget, mMode, trackSq, mSkySum, mSkySq, mSkyW
    );

    if (!ranOnGpu) {
        parallelForRows(mHeight, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < mWidth; ++x) {
                    size_t pIdx = static_cast<size_t>(y) * mWidth + x;
                    size_t cIdx = pIdx * 3;
                    float r = 0, g = 0, b = 0;
                    bool ok = true;

                    if (mMode == StackMode::STAR_TRAILS) {
                        r = frame.rgb[cIdx];
                        g = frame.rgb[cIdx + 1];
                        b = frame.rgb[cIdx + 2];
                        float curLum = 0.2126f * mSkySum[cIdx] + 0.7152f * mSkySum[cIdx + 1] + 0.0722f * mSkySum[cIdx + 2];
                        float newLum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        if (newLum > curLum || mSkyW[pIdx] == 0.0f) {
                            mSkySum[cIdx] = r;
                            mSkySum[cIdx + 1] = g;
                            mSkySum[cIdx + 2] = b;
                        }
                        mSkyW[pIdx] = 1.0f;
                    } else {
                        double sx, sy;
                        refToTarget.apply(static_cast<double>(x), static_cast<double>(y), sx, sy);
                        sampleBilinear(frame, sx, sy, r, g, b, ok);
                        if (ok) {
                            mSkySum[cIdx]     += r;
                            mSkySum[cIdx + 1] += g;
                            mSkySum[cIdx + 2] += b;
                            mSkyW[pIdx]       += 1.0f;
                            if (trackSq) {
                                mSkySq[cIdx]     += r * r;
                                mSkySq[cIdx + 1] += g * g;
                                mSkySq[cIdx + 2] += b * b;
                            }
                        }
                    }
                }
            }
        });
    }

    // Freeze Ground: parallel unaligned foreground accumulation in RAM
    if (mMode == StackMode::FREEZE_GROUND && !mGndSum.empty()) {
        parallelForRows(mHeight, [&](int y0, int y1) {
            size_t pBegin = static_cast<size_t>(y0) * mWidth;
            size_t pEnd = static_cast<size_t>(y1) * mWidth;
            for (size_t i = pBegin; i < pEnd; ++i) {
                if (mSkyMask[i] < 0.99f) {
                    size_t c = i * 3;
                    mGndSum[c]     += frame.rgb[c];
                    mGndSum[c + 1] += frame.rgb[c + 1];
                    mGndSum[c + 2] += frame.rgb[c + 2];
                    mGndW[i]       += 1.0f;
                }
            }
        });
    }

    mDirtyPass1 = true;
    return true;
}

bool DiskCheckpointAccumulator::beginSigmaPass2() {
    flushCheckpoint(false);
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    const size_t rgbCount = px * 3;

    mP1Mean.assign(rgbCount, 0.0f);
    mP1Std.assign(rgbCount, 0.0f);

    parallelForRows(mHeight, [&](int y0, int y1) {
        size_t pBegin = static_cast<size_t>(y0) * mWidth;
        size_t pEnd = static_cast<size_t>(y1) * mWidth;
        for (size_t i = pBegin; i < pEnd; ++i) {
            float w = mSkyW[i];
            if (w < 1.0f) continue;
            float invW = 1.0f / w;
            for (int c = 0; c < 3; ++c) {
                size_t idx = i * 3 + c;
                float m = mSkySum[idx] * invW;
                float var = std::max(0.0f, mSkySq[idx] * invW - m * m);
                mP1Mean[idx] = m;
                mP1Std[idx] = std::sqrt(var);
            }
        }
    });

    // Free Pass 1 sky_sq from RAM now that stdDev is computed (saves ~506 MB at 42MP!)
    std::vector<float>().swap(mSkySq);

    mP2Sum.assign(rgbCount, 0.0f);
    mP2W.assign(px, 0.0f);

    bool ok = writeFloatFile(mWorkDir + "/p1_mean.bin", mP1Mean)
           && writeFloatFile(mWorkDir + "/p1_std.bin", mP1Std);
    mDirtyPass2 = true;
    return ok;
}

bool DiskCheckpointAccumulator::accumulateFramePass2(const ImageF32& inputFrame, const Homography& targetToRef, float sigmaKappa) {
    if (inputFrame.width != mWidth || inputFrame.height != mHeight) return false;
    if (mP1Mean.empty() || mP2Sum.empty()) return false;

    const ImageF32* framePtr = &inputFrame;
    ImageF32 calibrated;
    if (mMasterDark.size() == inputFrame.rgb.size()) {
        calibrated = inputFrame;
        subtractDarkInPlace(calibrated);
        framePtr = &calibrated;
    }
    const ImageF32& frame = *framePtr;

    Homography refToTarget = targetToRef.inverse();
    if (!refToTarget.valid) refToTarget = Homography::identity();

    bool ranOnGpu = VulkanComputeAccelerator::instance().runPass2(
        frame, refToTarget, sigmaKappa, mP1Mean, mP1Std, mP2Sum, mP2W
    );

    if (!ranOnGpu) {
        parallelForRows(mHeight, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                for (int x = 0; x < mWidth; ++x) {
                    double sx, sy;
                    refToTarget.apply(static_cast<double>(x), static_cast<double>(y), sx, sy);
                    float r, g, b;
                    bool ok = false;
                    sampleBilinear(frame, sx, sy, r, g, b, ok);
                    if (!ok) continue;

                    size_t pIdx = static_cast<size_t>(y) * mWidth + x;
                    size_t cIdx = pIdx * 3;
                    float tr = std::max(mP1Std[cIdx] * sigmaKappa, 0.004f);
                    float tg = std::max(mP1Std[cIdx + 1] * sigmaKappa, 0.004f);
                    float tb = std::max(mP1Std[cIdx + 2] * sigmaKappa, 0.004f);
                    if (std::abs(r - mP1Mean[cIdx]) <= tr &&
                        std::abs(g - mP1Mean[cIdx + 1]) <= tg &&
                        std::abs(b - mP1Mean[cIdx + 2]) <= tb) {
                        mP2Sum[cIdx]     += r;
                        mP2Sum[cIdx + 1] += g;
                        mP2Sum[cIdx + 2] += b;
                        mP2W[pIdx]       += 1.0f;
                    }
                }
            }
        });
    }

    mDirtyPass2 = true;
    return true;
}

bool DiskCheckpointAccumulator::finalizeToLinearImage(bool usedSigmaPass2, ImageF32& outLinear) {
    flushCheckpoint(usedSigmaPass2);
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    const size_t rgbCount = px * 3;

    const std::vector<float>& skySum = usedSigmaPass2 ? mP2Sum : mSkySum;
    const std::vector<float>& skyW   = usedSigmaPass2 ? mP2W   : mSkyW;
    const bool hasFallback = usedSigmaPass2 && !mP1Mean.empty();
    const bool hasGround = (mMode == StackMode::FREEZE_GROUND) && !mGndSum.empty() && !mGndW.empty();

    outLinear.width = mWidth;
    outLinear.height = mHeight;
    outLinear.rgb.resize(rgbCount, 0.0f);

    parallelForRows(mHeight, [&](int y0, int y1) {
        size_t pBegin = static_cast<size_t>(y0) * mWidth;
        size_t pEnd = static_cast<size_t>(y1) * mWidth;
        for (size_t i = pBegin; i < pEnd; ++i) {
            size_t c = i * 3;
            float sr = 0, sg = 0, sb = 0;
            if (skyW[i] > 0.0f) {
                float inv = 1.0f / skyW[i];
                sr = skySum[c] * inv;
                sg = skySum[c + 1] * inv;
                sb = skySum[c + 2] * inv;
            } else if (hasFallback) {
                sr = mP1Mean[c];
                sg = mP1Mean[c + 1];
                sb = mP1Mean[c + 2];
            }

            if (hasGround && mGndW[i] > 0.0f) {
                float invG = 1.0f / mGndW[i];
                float gr = mGndSum[c] * invG;
                float gg = mGndSum[c + 1] * invG;
                float gb = mGndSum[c + 2] * invG;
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
    });

    std::ofstream ofs(mWorkDir + "/stacked_linear.bin", std::ios::binary | std::ios::trunc);
    if (ofs) {
        ofs.write(reinterpret_cast<const char*>(&mWidth), sizeof(int));
        ofs.write(reinterpret_cast<const char*>(&mHeight), sizeof(int));
        ofs.write(reinterpret_cast<const char*>(outLinear.rgb.data()), static_cast<std::streamsize>(rgbCount * sizeof(float)));
    }
    return true;
}

} // namespace darksky
