#pragma once

#include "block_pool.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace darksky {

// Flat numeric buffer. Unlike std::vector it does not clear memory it is about to overwrite, and large
// blocks are recycled between frames. 64 spare bytes allow wide SIMD reads past the end.
template <typename T>
class Buffer {
public:
    Buffer() = default;
    ~Buffer() { release(); }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    Buffer(Buffer&& o) noexcept : mData(std::exchange(o.mData, nullptr)), mSize(std::exchange(o.mSize, 0)) {}
    Buffer& operator=(Buffer&& o) noexcept {
        if (this != &o) {
            release();
            mData = std::exchange(o.mData, nullptr);
            mSize = std::exchange(o.mSize, 0);
        }
        return *this;
    }

    void allocate(size_t n) { if (n != mSize || !mData) acquire(n, false); } // contents undefined
    void zeroed(size_t n) { acquire(n, true); }
    void release() {
        if (mData) BlockPool::give(mData, blockBytes(mSize));
        mData = nullptr;
        mSize = 0;
    }

    T* data() { return mData; }
    const T* data() const { return mData; }
    size_t size() const { return mSize; }
    size_t bytes() const { return mSize * sizeof(T); }
    bool empty() const { return mSize == 0; }
    T& operator[](size_t i) { return mData[i]; }
    const T& operator[](size_t i) const { return mData[i]; }

private:
    static size_t blockBytes(size_t n) { return n * sizeof(T) + 64; }
    void acquire(size_t n, bool zero) {
        release();
        mData = static_cast<T*>(BlockPool::take(blockBytes(n), zero));
        if (!mData) throw std::bad_alloc();
        mSize = n;
    }

    T* mData = nullptr;
    size_t mSize = 0;
};

// Decoded frames are stored as 16-bit codes for linear light in [-1/16, 1]. The headroom below zero keeps
// read noise symmetric around black, so averaging many dark-sky pixels is unbiased. One code step (1.6e-5)
// is about a quarter of a 14-bit ADC step, at half the memory and bandwidth of float32.
constexpr float kLinearFloor = -0.0625f;
constexpr float kCodeToLinear = (1.0f - kLinearFloor) / 65535.0f;
constexpr float kLinearToCode = 65535.0f / (1.0f - kLinearFloor);
constexpr float kCodeZero = -kLinearFloor * kLinearToCode; // code value of linear 0.0 (3855)

struct Frame {
    int width = 0;
    int height = 0;
    Buffer<uint16_t> rgb; // interleaved, width * height * 3 codes
    // Luminance covariance (px^2, xy term) that 2x2 binning adds because the two green sites sit on a
    // diagonal. Without removing it, sharp stars in binned frames look trailed at 45 degrees.
    float binSkew = 0.0f;

    bool empty() const { return width <= 0 || height <= 0 || rgb.empty(); }
    size_t pixelCount() const { return static_cast<size_t>(width) * static_cast<size_t>(height); }
    void allocate(int w, int h) {
        width = w;
        height = h;
        rgb.allocate(static_cast<size_t>(w) * h * 3);
    }
};

// Small single-channel map (sky mask, 0 = ground .. 255 = sky) sampled in normalised image coordinates.
struct MaskMap {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> v;

    bool empty() const { return v.empty(); }

    // Bilinear lookup of one output row; out has outW entries.
    void sampleRow(float normY, int outW, uint8_t* out) const;
    float sample(float normX, float normY) const;
};

struct Star {
    float x = 0.0f;
    float y = 0.0f;
    float flux = 0.0f;
    float peak = 0.0f;
    float fwhm = 2.5f;         // px in frame coordinates
    float eccentricity = 0.0f; // 0 = perfectly round, -> 1 = heavily trailed
    float angleRad = 0.0f;     // major axis orientation in radians
};

enum class RejectReason : int {
    OK = 0,
    TOO_FEW_STARS = 1,
    BLURRY = 2,
    TRAILED = 3,
    CLOUDY_OR_BRIGHT = 4,
    DECODE_ERROR = 5,
    ALIGN_FAILED = 6
};

struct FrameQuality {
    int starCount = 0;
    float medianFwhm = 0.0f; // px, normalised to a frame 4000 px on its long edge (10 MP scale)
    float medianEccentricity = 0.0f;
    float medianAngleRad = 0.0f;
    float skyBackground = 0.0f;
    float skyRgb[3] = {0.0f, 0.0f, 0.0f};
    float qualityScore = 0.0f; // 0..100
    RejectReason rejectReason = RejectReason::OK;
};

struct QualityThresholds {
    int minStars = 12;
    float maxFwhm = 4.5f;
    float maxEccentricity = 0.70f;
    float maxSkyBackground = 0.35f;
    float starDetectSigma = 5.0f;
};

struct Homography {
    // Maps target -> reference: [x', y', w']^T = H * [x, y, 1]^T
    double m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    int inliers = 0;
    float rms = 0.0f; // residual of the matched stars, px
    bool valid = false;

    static Homography identity() {
        Homography h;
        h.valid = true;
        return h;
    }

    Homography inverse() const;
    void apply(double x, double y, double& ox, double& oy) const;
};

enum class StackMode : int {
    FREEZE_GROUND = 0,
    SKY_ONLY = 1,
    STAR_TRAILS = 2
};

enum class AlignmentModel : int {
    HOMOGRAPHY = 0,
    AFFINE = 1
};

// Finite and of a size a setting or a pixel can have. The engine is built with -ffast-math, under which the
// compiler may assume isfinite() is always true, so this looks at the bits.
inline bool ordinary(float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    return (bits & 0x7FFFFFFFu) < 0x4B000000u; // below 8.4 million; infinity and NaN lie above
}

// A stroke that is replaced by its surroundings: a line from (x0, y0) to (x1, y1), r wide each side.
// In fractions of the picture's long edge.
struct HealStroke {
    float x0, y0, x1, y1, r;
};

// All radii are in pixels of the full-resolution stack, so preview, 1:1 view and export agree.
struct EditParams {
#define X(name, value, least, most) float name = value;
#include "edit_params.def"
#undef X
    std::vector<HealStroke> heal;

    // Every setting within its range; what is not a number at all becomes the default.
    EditParams clean() const {
        EditParams p;
#define X(name, value, least, most) if (ordinary(name)) p.name = name < least ? least : name > most ? most : name;
#include "edit_params.def"
#undef X
        for (const HealStroke& s : heal) {
            bool ok = ordinary(s.r) && s.r > 0.0f && s.r <= 0.02f && p.heal.size() < 2000;
            for (float v : {s.x0, s.y0, s.x1, s.y1}) ok = ok && ordinary(v) && v >= -0.5f && v <= 1.5f;
            if (ok) p.heal.push_back(s);
        }
        return p;
    }
};

enum EditIndex : int {
#define X(name, value, least, most) kEdit_##name,
#include "edit_params.def"
#undef X
    kEditCount
};

} // namespace darksky
