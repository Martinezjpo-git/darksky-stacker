#include "stack_accumulator.h"
#include "parallel_pool.h"
#include "raw_decoder.h"
#include "simd.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace darksky {

namespace {

constexpr uint8_t kGroundBelow = 253;  // mask values under this also gather an unaligned foreground
constexpr uint8_t kSkyAtLeast = 215;   // a source pixel counts as sky from here up (well clear of the edge)

class File {
public:
    File(const std::string& path, int flags) : fd(open(path.c_str(), flags | O_CLOEXEC, 0600)) {}
    ~File() { if (fd >= 0) close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    bool ok() const { return fd >= 0; }
    bool write(const void* p, size_t n) {
        const char* c = static_cast<const char*>(p);
        while (n > 0) {
            const ssize_t w = ::write(fd, c, std::min<size_t>(n, 32u << 20));
            if (w <= 0) return false;
            c += w;
            n -= static_cast<size_t>(w);
        }
        return true;
    }
    bool read(void* p, size_t n) {
        char* c = static_cast<char*>(p);
        while (n > 0) {
            const ssize_t r = ::read(fd, c, std::min<size_t>(n, 32u << 20));
            if (r <= 0) return false;
            c += r;
            n -= static_cast<size_t>(r);
        }
        return true;
    }
    bool sync() { return fdatasync(fd) == 0; }
    const int fd;
};

struct CheckpointHeader {
    char magic[4] = {'D', 'S', 'K', '2'};
    int32_t width = 0, height = 0, mode = 0, sigma = 0, pass = 0;
    float pivot[3] = {0, 0, 0};
    uint32_t stateBytes = 0;
};

std::string passPath(const std::string& dir, bool pass2) { return dir + (pass2 ? "/pass2.ckpt" : "/pass1.ckpt"); }

bool readHeader(File& f, CheckpointHeader& h, std::string& state) {
    if (!f.ok() || !f.read(&h, sizeof h) || std::memcmp(h.magic, "DSK2", 4) != 0 || h.stateBytes > (64u << 20)) return false;
    state.resize(h.stateBytes);
    return f.read(state.data(), state.size());
}

// Two-sided Student-t threshold with the same tail probability as kappa sigmas of a normal distribution.
// With few frames the noise estimate is itself noisy, and a fixed kappa would throw away good data.
double tThreshold(double kappa, int dof) {
    const double tail = std::erfc(kappa / std::sqrt(2.0));
    if (dof <= 1) return 1.0 / std::tan(1.5707963267948966 * tail);
    if (dof == 2) {
        const double c = 1.0 - tail;
        return c * std::sqrt(2.0 / (1.0 - c * c));
    }
    const double z = kappa, z3 = z * z * z, z5 = z3 * z * z, z7 = z5 * z * z, v = dof;
    return z + (z3 + z) / (4 * v) + (5 * z5 + 16 * z3 + 3 * z) / (96 * v * v) + (3 * z7 + 19 * z5 + 17 * z3 - 15 * z) / (384 * v * v * v);
}

} // namespace

bool StackAccumulator::initOrResume(const std::string& workDir, int width, int height, StackMode mode, bool useSigmaClip, bool resume) {
    if (width < 16 || height < 16) return false;
    mWorkDir = workDir;
    mWidth = width;
    mHeight = height;
    mMode = mode;
    mUseSigmaClip = useSigmaClip && mode != StackMode::STAR_TRAILS;
    mPass2 = false;
    mPivot[0] = mPivot[1] = mPivot[2] = 0.0f;

    const size_t px = static_cast<size_t>(width) * height;
    const auto loadMaster = [&](const char* name, Buffer<uint16_t>& master) {
        File f(mWorkDir + name, O_RDONLY);
        struct stat st{};
        if (!f.ok() || fstat(f.fd, &st) != 0 || static_cast<size_t>(st.st_size) != px * 3 * sizeof(uint16_t)) return;
        master.allocate(px * 3);
        if (!f.read(master.data(), master.bytes())) master.release();
    };
    loadMaster("/master_dark.bin", mMasterDark);
    loadMaster("/master_flat.bin", mFlatGain);

    if (resume && loadPass(passPath(workDir, false), false)) {
        struct stat st{};
        if (stat(passPath(workDir, true).c_str(), &st) == 0) {
            if (!beginPass2() || !loadPass(passPath(workDir, true), true)) return false;
        }
        return true;
    }
    if (resume) return false; // the caller asked to continue but there is nothing intact to continue from
    deleteCheckpoints(workDir);
    mSum.zeroed(px * 3);
    mCount.zeroed(px);
    if (mUseSigmaClip) mSq.zeroed(px * 3); else mSq.release();
    if (mode == StackMode::FREEZE_GROUND) {
        mGroundSum.zeroed(px * 3);
        mGroundCount.zeroed(px);
    } else {
        mGroundSum.release();
        mGroundCount.release();
    }
    return true;
}

bool StackAccumulator::loadPass(const std::string& path, bool pass2) {
    File f(path, O_RDONLY);
    CheckpointHeader h;
    std::string state;
    if (!readHeader(f, h, state)) return false;
    if (h.width != mWidth || h.height != mHeight || h.mode != static_cast<int>(mMode) || h.sigma != (mUseSigmaClip ? 1 : 0) || h.pass != (pass2 ? 2 : 1)) return false;
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    if (pass2) return f.read(mKeptSum.data(), mKeptSum.bytes()) && f.read(mKeptCount.data(), mKeptCount.bytes());
    std::memcpy(mPivot, h.pivot, sizeof mPivot);
    mSum.allocate(px * 3);
    mCount.allocate(px);
    if (!f.read(mSum.data(), mSum.bytes()) || !f.read(mCount.data(), mCount.bytes())) return false;
    if (mUseSigmaClip) {
        mSq.allocate(px * 3);
        if (!f.read(mSq.data(), mSq.bytes())) return false;
    }
    if (mMode == StackMode::FREEZE_GROUND) {
        mGroundSum.allocate(px * 3);
        mGroundCount.allocate(px);
        if (!f.read(mGroundSum.data(), mGroundSum.bytes()) || !f.read(mGroundCount.data(), mGroundCount.bytes())) return false;
    }
    return true;
}

bool StackAccumulator::writeCheckpoint(const std::string& state) {
    const std::string path = passPath(mWorkDir, mPass2), tmp = path + ".tmp";
    {
        File f(tmp, O_WRONLY | O_CREAT | O_TRUNC);
        CheckpointHeader h;
        h.width = mWidth;
        h.height = mHeight;
        h.mode = static_cast<int>(mMode);
        h.sigma = mUseSigmaClip ? 1 : 0;
        h.pass = mPass2 ? 2 : 1;
        std::memcpy(h.pivot, mPivot, sizeof mPivot);
        h.stateBytes = static_cast<uint32_t>(state.size());
        bool ok = f.ok() && f.write(&h, sizeof h) && f.write(state.data(), state.size());
        if (mPass2) {
            ok = ok && f.write(mKeptSum.data(), mKeptSum.bytes()) && f.write(mKeptCount.data(), mKeptCount.bytes());
        } else {
            ok = ok && f.write(mSum.data(), mSum.bytes()) && f.write(mCount.data(), mCount.bytes());
            ok = ok && f.write(mSq.data(), mSq.bytes());
            ok = ok && f.write(mGroundSum.data(), mGroundSum.bytes()) && f.write(mGroundCount.data(), mGroundCount.bytes());
        }
        if (!ok || !f.sync()) {
            unlink(tmp.c_str());
            return false;
        }
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

std::string StackAccumulator::readCheckpointState(const std::string& workDir) {
    for (bool pass2 : {true, false}) {
        File f(passPath(workDir, pass2), O_RDONLY);
        CheckpointHeader h;
        std::string state;
        if (readHeader(f, h, state)) return state;
    }
    return "";
}

void StackAccumulator::deleteCheckpoints(const std::string& workDir) {
    for (bool pass2 : {true, false}) {
        unlink(passPath(workDir, pass2).c_str());
        unlink((passPath(workDir, pass2) + ".tmp").c_str());
    }
}

// --- Sky mask ---
bool StackAccumulator::setSkyMask(const MaskMap& grid, float featherPx) {
    if (mWidth <= 0 || grid.empty()) return false;
    // Work at quarter scale: the feather hides the difference and it is 16x less to blur.
    MaskMap m;
    m.width = (mWidth + 3) / 4;
    m.height = (mHeight + 3) / 4;
    m.v.resize(static_cast<size_t>(m.width) * m.height);
    parallelForRows(m.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) grid.sampleRow((y + 0.5f) / m.height, m.width, &m.v[static_cast<size_t>(y) * m.width]);
    });
    const int rad = std::clamp(static_cast<int>(std::lround(featherPx / 8.0f)), 0, 32);
    if (rad > 0) {
        const int w = m.width, h = m.height;
        std::vector<uint8_t> tmp(m.v.size());
        const int win = 2 * rad + 1;
        for (int pass = 0; pass < 2; ++pass) { // two box passes make a smooth, tent-shaped edge
            parallelForRows(h, [&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    const uint8_t* s = &m.v[static_cast<size_t>(y) * w];
                    uint8_t* d = &tmp[static_cast<size_t>(y) * w];
                    int acc = 0;
                    for (int k = -rad; k <= rad; ++k) acc += s[std::clamp(k, 0, w - 1)];
                    for (int x = 0; x < w; ++x) {
                        d[x] = static_cast<uint8_t>((acc + win / 2) / win);
                        acc += s[std::min(x + rad + 1, w - 1)] - s[std::max(x - rad, 0)];
                    }
                }
            });
            ParallelPool::instance().parallelFor(0, w, [&](int x0, int x1) {
                std::vector<int> acc(x1 - x0, 0);
                auto row = [&](int y) { return &tmp[static_cast<size_t>(std::clamp(y, 0, h - 1)) * w]; };
                for (int k = -rad; k <= rad; ++k) for (int x = x0; x < x1; ++x) acc[x - x0] += row(k)[x];
                for (int y = 0; y < h; ++y) {
                    uint8_t* d = &m.v[static_cast<size_t>(y) * w];
                    const uint8_t* add = row(y + rad + 1);
                    const uint8_t* sub = row(y - rad);
                    for (int x = x0; x < x1; ++x) {
                        d[x] = static_cast<uint8_t>((acc[x - x0] + win / 2) / win);
                        acc[x - x0] += add[x] - sub[x];
                    }
                }
            }, 64);
        }
    }
    mMaskGrid = std::move(m);
    buildMaskPixels();

    File f(mWorkDir + "/sky_mask.map", O_WRONLY | O_CREAT | O_TRUNC);
    const int32_t dims[2] = {mMaskGrid.width, mMaskGrid.height};
    return f.ok() && f.write(dims, sizeof dims) && f.write(mMaskGrid.v.data(), mMaskGrid.v.size());
}

void StackAccumulator::buildMaskPixels() {
    mMask.allocate(static_cast<size_t>(mWidth) * mHeight);
    parallelForRows(mHeight, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) mMaskGrid.sampleRow((y + 0.5f) / mHeight, mWidth, &mMask[static_cast<size_t>(y) * mWidth]);
    });
    mTilesX = (mWidth + 15) / 16;
    const int tilesY = (mHeight + 15) / 16;
    mMaskTiles.assign(static_cast<size_t>(mTilesX) * tilesY, 1);
    ParallelPool::instance().parallelFor(0, tilesY, [&](int t0, int t1) {
        for (int ty = t0; ty < t1; ++ty) for (int tx = 0; tx < mTilesX; ++tx) {
            uint8_t lo = 255, hi = 0;
            for (int y = ty * 16; y < std::min(mHeight, ty * 16 + 16); ++y) {
                const uint8_t* m = &mMask[static_cast<size_t>(y) * mWidth];
                for (int x = tx * 16; x < std::min(mWidth, tx * 16 + 16); ++x) {
                    lo = std::min(lo, m[x]);
                    hi = std::max(hi, m[x]);
                }
            }
            mMaskTiles[static_cast<size_t>(ty) * mTilesX + tx] = lo >= kSkyAtLeast ? 2 : (hi < kSkyAtLeast ? 0 : 1);
        }
    }, 4);
}

// --- Darks and flats ---
bool StackAccumulator::accumulateCalibration(const Frame& f) {
    if (f.width != mWidth || f.height != mHeight) return false;
    if (mCalSum.empty()) {
        mCalSum.zeroed(f.rgb.size());
        mCalFrames = 0;
    }
    parallelForRows(mHeight, [&](int y0, int y1) {
        const size_t b = static_cast<size_t>(y0) * mWidth * 3, e = static_cast<size_t>(y1) * mWidth * 3;
        for (size_t i = b; i < e; ++i) mCalSum[i] += static_cast<float>(f.rgb[i]);
    });
    ++mCalFrames;
    return true;
}

bool StackAccumulator::finalizeMasterDark() {
    if (mCalFrames <= 0) return false;
    mMasterDark.allocate(mCalSum.size());
    const float inv = 1.0f / mCalFrames;
    parallelForRows(mHeight, [&](int y0, int y1) {
        const size_t b = static_cast<size_t>(y0) * mWidth * 3, e = static_cast<size_t>(y1) * mWidth * 3;
        for (size_t i = b; i < e; ++i) mMasterDark[i] = static_cast<uint16_t>(static_cast<int>(mCalSum[i] * inv + 0.5f));
    });
    mCalSum.release();
    mCalFrames = 0;
    File f(mWorkDir + "/master_dark.bin", O_WRONLY | O_CREAT | O_TRUNC);
    return f.ok() && f.write(mMasterDark.data(), mMasterDark.bytes());
}

// Turns the averaged flats into a gain per pixel and channel: 1 at the centre, more where the lens or a
// speck of dust lets less light through. The colour of the light they were taken in cancels out.
bool StackAccumulator::finalizeMasterFlat() {
    if (mCalFrames <= 0) return false;
    const float inv = 1.0f / mCalFrames;
    double centre[3] = {0, 0, 0};
    size_t n = 0;
    for (int y = mHeight * 15 / 32; y < mHeight * 17 / 32; y += 2) for (int x = mWidth * 15 / 32; x < mWidth * 17 / 32; x += 2, ++n) {
        for (int c = 0; c < 3; ++c) centre[c] += mCalSum[(static_cast<size_t>(y) * mWidth + x) * 3 + c] * inv - kCodeZero;
    }
    bool usable = n > 0;
    for (double& c : centre) { // too dark carries no information, burnt out hides the falloff
        c /= std::max<size_t>(n, 1);
        usable = usable && c > 0.01 * kLinearToCode && c < 0.98 * kLinearToCode;
    }
    if (usable) {
        mFlatGain.allocate(mCalSum.size());
        parallelForRows(mHeight, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) for (int x = 0; x < mWidth; ++x) for (int c = 0; c < 3; ++c) {
                const size_t i = (static_cast<size_t>(y) * mWidth + x) * 3 + c;
                const float v = std::max(mCalSum[i] * inv - kCodeZero, 1.0f);
                mFlatGain[i] = static_cast<uint16_t>(std::clamp(static_cast<float>(centre[c]) / v, 0.25f, 8.0f) * kFlatUnit + 0.5f);
            }
        });
    }
    mCalSum.release();
    mCalFrames = 0;
    if (!usable) return false;
    File f(mWorkDir + "/master_flat.bin", O_WRONLY | O_CREAT | O_TRUNC);
    return f.ok() && f.write(mFlatGain.data(), mFlatGain.bytes());
}

void StackAccumulator::calibrate(Frame& frame) const {
    const bool dark = mMasterDark.size() == frame.rgb.size(), flat = mFlatGain.size() == frame.rgb.size();
    if (!dark && !flat) return;
    const float zero = kCodeZero;
    parallelForRows(mHeight, [&](int y0, int y1) {
        const size_t b = static_cast<size_t>(y0) * mWidth * 3, e = static_cast<size_t>(y1) * mWidth * 3;
        uint16_t* __restrict v = frame.rgb.data();
        const uint16_t* __restrict d = mMasterDark.data();
        const uint16_t* __restrict g = mFlatGain.data();
        if (dark) for (size_t i = b; i < e; ++i) v[i] = static_cast<uint16_t>(static_cast<int>(std::min(std::max(static_cast<float>(v[i]) - static_cast<float>(d[i]) + zero, 0.0f), 65534.5f) + 0.5f));
        if (flat) for (size_t i = b; i < e; ++i) v[i] = static_cast<uint16_t>(static_cast<int>(std::min(std::max((static_cast<float>(v[i]) - zero) * static_cast<float>(g[i]) * (1.0f / kFlatUnit) + zero, 0.0f), 65535.0f)));
    });
}

void StackAccumulator::setReferenceSky(const float sky[3]) {
    // The pivot is baked into the sums, so it may only change while they are empty.
    if (mMode != StackMode::STAR_TRAILS) std::memcpy(mPivot, sky, sizeof mPivot);
}

namespace {

constexpr int kBlock = 16; // pixels handed to a kernel at once

struct SumKernel {
    float* __restrict sum;
    float* __restrict sq; // null when variance is not needed
    uint16_t* __restrict count;

    void pixel(size_t i, const v4f& v) const {
        for (int c = 0; c < 3; ++c) sum[i * 3 + c] += v[c];
        if (sq) for (int c = 0; c < 3; ++c) sq[i * 3 + c] += v[c] * v[c];
        ++count[i];
    }
    void block(size_t i, const float* __restrict v) const {
        float* __restrict s = sum + i * 3;
        for (int k = 0; k < kBlock * 3; ++k) s[k] += v[k];
        if (sq) {
            float* __restrict t = sq + i * 3;
            for (int k = 0; k < kBlock * 3; ++k) t[k] += v[k] * v[k];
        }
        uint16_t* __restrict n = count + i;
        for (int k = 0; k < kBlock; ++k) ++n[k];
    }
};

// Each sample is judged against the mean and variance of the *other* samples at its pixel, worked out in
// closed form from the pass 1 totals. Judging it against totals that include itself lets a bright satellite
// inflate the variance and hide: with n frames its z-score cannot exceed sqrt(n - 1).
struct ClipKernel {
    const float* __restrict mean;
    const float* __restrict var;
    const uint16_t* __restrict count;
    const float* __restrict kappaSq;
    float varFloor;
    float* __restrict kept;
    uint16_t* __restrict keptCount;

    void pixel(size_t i, const v4f& v) const {
        const int n = count[i];
        if (n >= 3) {
            const float fn = static_cast<float>(n);
            for (int c = 0; c < 3; ++c) {
                const float d = v[c] - mean[i * 3 + c], own = d * d * fn / (fn - 1.0f);
                const float rest = std::max(var[i * 3 + c] * fn - own, varFloor * (fn - 2.0f));
                if (own * (fn - 2.0f) > rest * kappaSq[n]) return;
            }
        }
        for (int c = 0; c < 3; ++c) kept[i * 3 + c] += v[c];
        ++keptCount[i];
    }
    void block(size_t i, const float* __restrict v) const {
        const uint16_t* __restrict cnt = count + i;
        const int n = cnt[0];
        uint16_t diff = 0;
        for (int k = 1; k < kBlock; ++k) diff |= cnt[k] ^ cnt[0];
        if (diff || n < 3) {
            for (int k = 0; k < kBlock; ++k) pixel(i + k, v4f{v[k * 3], v[k * 3 + 1], v[k * 3 + 2], 0.0f});
            return;
        }
        const float fn = static_cast<float>(n), a = fn / (fn - 1.0f), b = fn - 2.0f, lowest = varFloor * b, limit = kappaSq[n];
        const float* __restrict m = mean + i * 3;
        const float* __restrict s2 = var + i * 3;
        float ok[kBlock * 3];
        for (int k = 0; k < kBlock * 3; ++k) {
            const float d = v[k] - m[k], own = d * d * a;
            ok[k] = own * b <= std::max(s2[k] * fn - own, lowest) * limit ? 1.0f : 0.0f;
        }
        float all = 1.0f;
        for (int k = 0; k < kBlock * 3; ++k) all *= ok[k];
        float* __restrict out = kept + i * 3;
        uint16_t* __restrict outN = keptCount + i;
        if (all == 1.0f) {
            for (int k = 0; k < kBlock * 3; ++k) out[k] += v[k];
            for (int k = 0; k < kBlock; ++k) ++outN[k];
            return;
        }
        for (int k = 0; k < kBlock; ++k) {
            if (ok[k * 3] * ok[k * 3 + 1] * ok[k * 3 + 2] == 0.0f) continue;
            for (int c = 0; c < 3; ++c) out[k * 3 + c] += v[k * 3 + c];
            ++outN[k];
        }
    }
};

} // namespace

// Walks every output row, mapping each pixel into the frame and handing the kernel its bilinear sample
// (linear light, levelled, relative to the pivot). The projective divide is done every 16 pixels and
// interpolated between; for a rotating sky the error is far below a thousandth of a pixel.
template <typename Kernel>
void StackAccumulator::warpRows(const Frame& frame, const Homography& h, const float* frameSky, bool gate, const Kernel& kernel) {
    const int w = mWidth, ht = mHeight;
    const v4f scale = splat(kCodeToLinear);
    v4f bias = splat(0.0f);
    for (int c = 0; c < 3; ++c) bias[c] = -kCodeZero * kCodeToLinear - (frameSky ? frameSky[c] : mPivot[c]);
    const uint16_t* src = frame.rgb.data();
    const uint8_t* mask = gate && !mMask.empty() ? mMask.data() : nullptr;
    const uint8_t* tiles = mask ? mMaskTiles.data() : nullptr;
    const int tilesX = mTilesX;
    const size_t stride = static_cast<size_t>(w) * 3;

    auto sample = [=](const uint16_t* p, float px, float py) {
        const uint16_t* q = p + stride;
        const v4f p00 = loadCodes(p), p10 = loadCodes(p + 3), p01 = loadCodes(q), p11 = loadCodes(q + 3);
        const v4f tx = splat(px);
        const v4f top = p00 + (p10 - p00) * tx, bot = p01 + (p11 - p01) * tx;
        return (top + (bot - top) * splat(py)) * scale + bias;
    };

    parallelForRows(ht, [&](int y0, int y1) {
        constexpr int kStep = kBlock;
        for (int y = y0; y < y1; ++y) {
            double ax, ay;
            h.apply(0.0, y, ax, ay);
            for (int bx = 0; bx < w; bx += kStep) {
                double ex, ey;
                h.apply(bx + kStep, y, ex, ey);
                const float ddx = static_cast<float>((ex - ax) / kStep), ddy = static_cast<float>((ey - ay) / kStep);
                // Integer base (at or below every sample) + small positive float part: precision does not
                // depend on image size, and truncation is a floor.
                const int ix = static_cast<int>(std::floor(std::min(ax, ex))), iy = static_cast<int>(std::floor(std::min(ay, ey)));
                const float rx = static_cast<float>(ax - ix), ry = static_cast<float>(ay - iy);
                const int hiX = static_cast<int>(std::max(ax, ex)) + 1, hiY = static_cast<int>(std::max(ay, ey)) + 1;
                const int end = std::min(kStep, w - bx);
                const size_t dst = static_cast<size_t>(y) * w + bx;
                ax = ex;
                ay = ey;
                if (hiX < -1 || hiY < -1 || ix > w || iy > ht) continue; // block maps outside the frame

                if (ix >= 0 && iy >= 0 && hiX < w - 1 && hiY < ht - 1 && bx + kStep < w) {
                    int kind = 2;
                    if (tiles) {
                        const uint8_t a = tiles[(iy >> 4) * tilesX + (ix >> 4)], b = tiles[(iy >> 4) * tilesX + (hiX >> 4)];
                        const uint8_t c = tiles[(hiY >> 4) * tilesX + (ix >> 4)], d = tiles[(hiY >> 4) * tilesX + (hiX >> 4)];
                        const uint8_t mid = tiles[((iy + hiY) >> 5) * tilesX + ((ix + hiX) >> 5)];
                        if (!(a | b | c | d | mid)) continue; // all ground
                        kind = (a & b & c & d & mid) == 2 ? 2 : 1;
                    }
                    if (kind == 2) {
                        alignas(32) float block[kStep * 3 + 4];
                        const uint16_t* base = src + static_cast<size_t>(iy) * stride + static_cast<size_t>(ix) * 3;
                        for (int k = 0; k < kStep; ++k) {
                            const float px = rx + ddx * k, py = ry + ddy * k;
                            const int fx = static_cast<int>(px), fy = static_cast<int>(py);
                            store4(block + k * 3, sample(base + static_cast<ptrdiff_t>(fy * static_cast<ptrdiff_t>(stride)) + fx * 3, px - fx, py - fy));
                        }
                        kernel.block(dst, block);
                        continue;
                    }
                }

                for (int k = 0; k < end; ++k) {
                    float px = rx + ddx * k, py = ry + ddy * k;
                    const int fx = static_cast<int>(px), fy = static_cast<int>(py);
                    int sx = ix + fx, sy = iy + fy;
                    px -= fx;
                    py -= fy;
                    // Allow half a pixel past the border so the reference frame covers its own edges.
                    if (sx < 0 || sx >= w - 1) {
                        if (sx == -1 && px >= 0.5f) { sx = 0; px = 0.0f; }
                        else if (sx == w - 1 && px <= 0.5f) { sx = w - 2; px = 1.0f; }
                        else continue;
                    }
                    if (sy < 0 || sy >= ht - 1) {
                        if (sy == -1 && py >= 0.5f) { sy = 0; py = 0.0f; }
                        else if (sy == ht - 1 && py <= 0.5f) { sy = ht - 2; py = 1.0f; }
                        else continue;
                    }
                    if (mask && mask[static_cast<size_t>(sy + (py > 0.5f)) * w + sx + (px > 0.5f)] < kSkyAtLeast) continue;
                    kernel.pixel(dst + k, sample(src + static_cast<size_t>(sy) * stride + static_cast<size_t>(sx) * 3, px, py));
                }
            }
        }
    });
}

bool StackAccumulator::accumulatePass1(const Frame& frame, const Homography& targetToRef, const float* frameSky) {
    if (frame.width != mWidth || frame.height != mHeight || mPass2) return false;

    if (mMode == StackMode::STAR_TRAILS) {
        parallelForRows(mHeight, [&](int y0, int y1) {
            for (size_t i = static_cast<size_t>(y0) * mWidth; i < static_cast<size_t>(y1) * mWidth; ++i) {
                const uint16_t* p = &frame.rgb[i * 3];
                float* s = &mSum[i * 3];
                const float r = (p[0] - kCodeZero) * kCodeToLinear, g = (p[1] - kCodeZero) * kCodeToLinear, b = (p[2] - kCodeZero) * kCodeToLinear;
                if (mCount[i] == 0 || 0.2126f * (r - s[0]) + 0.7152f * (g - s[1]) + 0.0722f * (b - s[2]) > 0.0f) {
                    s[0] = r; s[1] = g; s[2] = b;
                }
                mCount[i] = 1;
            }
        });
        return true;
    }

    const Homography refToTarget = targetToRef.inverse();
    if (!refToTarget.valid) return false;
    const bool freeze = mMode == StackMode::FREEZE_GROUND && !mMask.empty();
    warpRows(frame, refToTarget, frameSky, freeze, SumKernel{mSum.data(), mSq.empty() ? nullptr : mSq.data(), mCount.data()});

    if (freeze) {
        parallelForRows(mHeight, [&](int y0, int y1) {
            for (size_t i = static_cast<size_t>(y0) * mWidth; i < static_cast<size_t>(y1) * mWidth; ++i) {
                if (mMask[i] >= kGroundBelow) continue;
                for (int c = 0; c < 3; ++c) mGroundSum[i * 3 + c] += (frame.rgb[i * 3 + c] - kCodeZero) * kCodeToLinear;
                ++mGroundCount[i];
            }
        });
    }
    return true;
}

bool StackAccumulator::beginPass2() {
    if (!mUseSigmaClip || mSq.empty() || mPass2) return false;
    const size_t px = static_cast<size_t>(mWidth) * mHeight;
    parallelForRows(mHeight, [&](int y0, int y1) {
        for (size_t i = static_cast<size_t>(y0) * mWidth; i < static_cast<size_t>(y1) * mWidth; ++i) {
            const float inv = mCount[i] ? 1.0f / mCount[i] : 0.0f;
            for (int c = 0; c < 3; ++c) {
                const float m = mSum[i * 3 + c] * inv;
                mSq[i * 3 + c] = std::max(0.0f, mSq[i * 3 + c] * inv - m * m);
                mSum[i * 3 + c] = m;
            }
        }
    });
    // A quarter of the typical pixel variance is the least noise we believe: at low frame counts some
    // pixels agree by chance, and their next honest sample would look like an outlier.
    std::vector<float> typical;
    for (size_t i = 0, step = std::max<size_t>(1, px / 20011); i < px; i += step) if (mCount[i] >= 3) typical.push_back(mSq[i * 3 + 1]);
    mVarFloor = 1e-10f;
    if (!typical.empty()) {
        std::nth_element(typical.begin(), typical.begin() + typical.size() / 2, typical.end());
        mVarFloor = std::max(mVarFloor, 0.25f * typical[typical.size() / 2]);
    }
    mKeptSum.zeroed(px * 3);
    mKeptCount.zeroed(px);
    mPass2 = true;
    return true;
}

bool StackAccumulator::accumulatePass2(const Frame& frame, const Homography& targetToRef, const float* frameSky, float kappa) {
    if (frame.width != mWidth || frame.height != mHeight || !mPass2) return false;
    const Homography refToTarget = targetToRef.inverse();
    if (!refToTarget.valid) return false;

    if (mKappaFor != kappa) {
        mKappaSq.assign(65536, 0.0f);
        for (int n = 3; n < 65536; ++n) {
            const double t = n < 2000 ? tThreshold(kappa, n - 2) : kappa;
            mKappaSq[n] = static_cast<float>(std::min(t * t, 1e12));
        }
        mKappaFor = kappa;
    }

    warpRows(frame, refToTarget, frameSky, mMode == StackMode::FREEZE_GROUND,
             ClipKernel{mSum.data(), mSq.data(), mCount.data(), mKappaSq.data(), mVarFloor, mKeptSum.data(), mKeptCount.data()});
    return true;
}

void StackAccumulator::resolveRow(int y, float* rgb) const {
    const size_t row = static_cast<size_t>(y) * mWidth;
    const bool ground = !mGroundSum.empty() && !mMask.empty();
    for (int x = 0; x < mWidth; ++x) {
        const size_t i = row + x, c = i * 3;
        float sky[3] = {0, 0, 0};
        bool haveSky = false;
        if (mPass2 && mKeptCount[i]) {
            const float inv = 1.0f / mKeptCount[i];
            for (int k = 0; k < 3; ++k) sky[k] = mKeptSum[c + k] * inv + mPivot[k];
            haveSky = true;
        } else if (mCount[i]) {
            const float inv = mPass2 ? 1.0f : 1.0f / mCount[i]; // in pass 2 the sums already hold means
            for (int k = 0; k < 3; ++k) sky[k] = mSum[c + k] * inv + mPivot[k];
            haveSky = true;
        }
        if (ground && mGroundCount[i]) {
            const float a = haveSky ? mMask[i] * (1.0f / 255.0f) : 0.0f, inv = (1.0f - a) / mGroundCount[i];
            for (int k = 0; k < 3; ++k) sky[k] = sky[k] * a + mGroundSum[c + k] * inv;
        }
        std::memcpy(rgb + static_cast<size_t>(x) * 3, sky, sizeof sky);
    }
}

bool StackAccumulator::finalizeToFile() const {
    const std::string path = mWorkDir + "/stacked_linear.bin", tmp = path + ".tmp";
    {
        File f(tmp, O_WRONLY | O_CREAT | O_TRUNC);
        const int32_t dims[2] = {mWidth, mHeight};
        if (!f.ok() || !f.write(dims, sizeof dims)) return false;
        const int block = 128; // stream in strips: no second full-size image in memory
        Buffer<float> buf;
        buf.allocate(static_cast<size_t>(mWidth) * block * 3);
        for (int y = 0; y < mHeight; y += block) {
            const int rows = std::min(block, mHeight - y);
            ParallelPool::instance().parallelFor(0, rows, [&](int a, int b) {
                for (int r = a; r < b; ++r) resolveRow(y + r, &buf[static_cast<size_t>(r) * mWidth * 3]);
            }, 8);
            if (!f.write(buf.data(), static_cast<size_t>(mWidth) * rows * 3 * sizeof(float))) {
                unlink(tmp.c_str());
                return false;
            }
        }
        if (!f.sync()) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool StackAccumulator::renderLive(int maxDim, std::vector<uint32_t>& argb, int& outW, int& outH) const {
    if (mCount.empty()) return false;
    const int step = std::max(1, (std::max(mWidth, mHeight) + maxDim - 1) / maxDim);
    outW = mWidth / step;
    outH = mHeight / step;
    std::vector<float> small(static_cast<size_t>(outW) * outH * 3);
    const int rows = std::min(3, step); // a few rows per output pixel: enough to look right, cheap
    ParallelPool::instance().parallelFor(0, outH, [&](int y0, int y1) {
        std::vector<float> line(static_cast<size_t>(mWidth) * 3);
        for (int y = y0; y < y1; ++y) {
            float* d = &small[static_cast<size_t>(y) * outW * 3];
            for (int r = 0; r < rows; ++r) {
                resolveRow(y * step + r * step / rows, line.data());
                for (int x = 0; x < outW; ++x) for (int k = 0; k < step; ++k) for (int c = 0; c < 3; ++c) d[x * 3 + c] += line[(static_cast<size_t>(x) * step + k) * 3 + c];
            }
            for (int i = 0; i < outW * 3; ++i) d[i] /= static_cast<float>(rows * step);
        }
    }, 8);
    autoStretchArgb(small, outW, outH, argb);
    return true;
}

// --- Decoded-frame cache ---
struct FrameCacheHeader {
    char magic[4] = {'D', 'S', 'F', '1'};
    int32_t width = 0, height = 0;
    float sky[3] = {0, 0, 0};
};

bool saveFrameCache(const std::string& path, const Frame& frame, const float sky[3]) {
    const std::string tmp = path + ".tmp";
    {
        File f(tmp, O_WRONLY | O_CREAT | O_TRUNC);
        FrameCacheHeader h;
        h.width = frame.width;
        h.height = frame.height;
        std::memcpy(h.sky, sky, sizeof h.sky);
        if (!f.ok() || !f.write(&h, sizeof h) || !f.write(frame.rgb.data(), frame.rgb.bytes())) {
            unlink(tmp.c_str());
            return false;
        }
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool loadFrameCache(const std::string& path, Frame& frame, float sky[3]) {
    File f(path, O_RDONLY);
    FrameCacheHeader h;
    if (!f.ok() || !f.read(&h, sizeof h) || std::memcmp(h.magic, "DSF1", 4) != 0 || h.width < 16 || h.height < 16 || h.width > 40000 || h.height > 40000) return false;
    frame.allocate(h.width, h.height);
    std::memcpy(sky, h.sky, sizeof h.sky);
    return f.read(frame.rgb.data(), frame.rgb.bytes());
}

} // namespace darksky
