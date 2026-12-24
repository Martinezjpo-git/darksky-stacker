#include "astro_editor.h"
#include "parallel_pool.h"
#include "star_align.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace darksky {

namespace {

constexpr float kR = 0.2126f, kG = 0.7152f, kB = 0.0722f;

float percentile(std::vector<float>& v, float p) {
    if (v.empty()) return 0.0f;
    const size_t i = static_cast<size_t>(std::clamp(p, 0.0f, 1.0f) * (v.size() - 1));
    std::nth_element(v.begin(), v.begin() + i, v.end());
    return v[i];
}

template <typename Fn>
void forRows(int h, Fn&& fn) { ParallelPool::instance().parallelFor(0, h, std::forward<Fn>(fn), 8); }

void luminance(const Buffer<float> (&c)[3], int w, int h, float* out) {
    forRows(h, [&](int y0, int y1) {
        const float* __restrict r = c[0].data();
        const float* __restrict g = c[1].data();
        const float* __restrict b = c[2].data();
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) out[i] = kR * r[i] + kG * g[i] + kB * b[i];
    });
}

std::vector<float> gaussianKernel(float sigma) { // half kernel, k[0] is the centre
    const int rad = std::max(1, static_cast<int>(std::ceil(sigma * 2.7f)));
    std::vector<float> k(rad + 1);
    float sum = 0.0f;
    for (int i = 0; i <= rad; ++i) {
        k[i] = std::exp(-0.5f * i * i / (sigma * sigma));
        sum += i ? 2 * k[i] : k[i];
    }
    for (float& v : k) v /= sum;
    return k;
}

// Separable Gaussian blur, edges replicated. Rows are combined whole so both passes vectorise.
void gaussianBlur(const float* src, float* dst, int w, int h, float sigma) {
    if (sigma < 0.3f) {
        std::memcpy(dst, src, static_cast<size_t>(w) * h * sizeof(float));
        return;
    }
    const std::vector<float> k = gaussianKernel(sigma);
    const int rad = static_cast<int>(k.size()) - 1;
    forRows(h, [&](int y0, int y1) {
        std::vector<float> col(static_cast<size_t>(w) + 2 * rad);
        for (int y = y0; y < y1; ++y) {
            float* __restrict v = col.data() + rad;
            const float* __restrict mid = src + static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) v[x] = mid[x] * k[0];
            for (int i = 1; i <= rad; ++i) {
                const float* __restrict a = src + static_cast<size_t>(std::max(0, y - i)) * w;
                const float* __restrict b = src + static_cast<size_t>(std::min(h - 1, y + i)) * w;
                const float kk = k[i];
                for (int x = 0; x < w; ++x) v[x] += (a[x] + b[x]) * kk;
            }
            for (int i = 1; i <= rad; ++i) { v[-i] = v[0]; v[w - 1 + i] = v[w - 1]; }
            float* __restrict out = dst + static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) out[x] = v[x] * k[0];
            for (int i = 1; i <= rad; ++i) {
                const float kk = k[i];
                const float* l = v - i;
                const float* r = v + i;
                for (int x = 0; x < w; ++x) out[x] += (l[x] + r[x]) * kk;
            }
        }
    });
}

struct Tap { int dx, dy; float w; };

// Star shape for deconvolution. Round stars take the fast separable blur; trailed ones a rotated kernel.
struct Psf {
    bool round = true;
    float sigma = 1.0f;
    std::vector<Tap> taps;
    int rad = 1;

    Psf(float major, float ellipticity, float angleDeg) {
        sigma = major;
        round = ellipticity < 0.05f;
        const float minor = std::max(std::min(major, 0.5f), major * std::sqrt(1.0f - ellipticity * ellipticity));
        rad = std::max(1, static_cast<int>(std::ceil(major * (round ? 2.7f : 2.3f))));
        if (round) return;
        const float t = angleDeg * 3.14159265f / 180.0f, ct = std::cos(t), st = std::sin(t);
        float sum = 0.0f;
        for (int y = -rad; y <= rad; ++y) for (int x = -rad; x <= rad; ++x) {
            const float a = (x * ct + y * st) / major, b = (-x * st + y * ct) / minor;
            const float v = std::exp(-0.5f * (a * a + b * b));
            if (v < 0.01f) continue;
            taps.push_back({x, y, v});
            sum += v;
        }
        for (Tap& p : taps) p.w /= sum;
    }

    void apply(const float* src, float* dst, int w, int h) const {
        if (round) {
            gaussianBlur(src, dst, w, h, sigma);
            return;
        }
        forRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* __restrict out = dst + static_cast<size_t>(y) * w;
                std::memset(out, 0, static_cast<size_t>(w) * sizeof(float));
                for (const Tap& p : taps) {
                    const float* __restrict row = src + static_cast<size_t>(std::clamp(y + p.dy, 0, h - 1)) * w;
                    const int a = std::max(0, -p.dx), b = std::min(w, w - p.dx);
                    for (int x = 0; x < a; ++x) out[x] += row[0] * p.w;
                    for (int x = a; x < b; ++x) out[x] += row[x + p.dx] * p.w;
                    for (int x = std::max(a, b); x < w; ++x) out[x] += row[w - 1] * p.w;
                }
            }
        });
    }
};

// Lookup over positive floats with constant relative precision: 128 steps per octave, interpolated.
class LogLut {
public:
    template <typename Fn>
    explicit LogLut(Fn&& fn) {
        for (int i = 0; i <= kSize; ++i) mTable[i] = fn(valueAt(i));
    }
    float operator()(float x) const {
        uint32_t bits;
        std::memcpy(&bits, &x, 4);
        const int i = static_cast<int>(bits >> 16) - kBase;
        if (i < 0) return mTable[0];
        if (i >= kSize) return mTable[kSize];
        const float f = static_cast<float>(bits & 0xFFFF) * (1.0f / 65536.0f);
        return mTable[i] + (mTable[i + 1] - mTable[i]) * f;
    }

private:
    static constexpr int kBase = (127 - 22) << 7;  // 2^-22
    static constexpr int kSize = 28 * 128;         // up to 2^6
    static float valueAt(int i) {
        const uint32_t bits = static_cast<uint32_t>(kBase + i) << 16;
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    std::array<float, kSize + 1> mTable;
};

// sRGB transfer curve, tabulated against sqrt(v) where it is nearly straight.
struct SrgbLut {
    static constexpr int kSize = 4096;
    float t[kSize + 2];
    SrgbLut() {
        for (int i = 0; i <= kSize + 1; ++i) {
            const double s = static_cast<double>(i) / kSize, v = s * s;
            t[i] = static_cast<float>(v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055);
        }
    }
    float operator()(float root) const { // root = sqrt(v), v in [0, 1]
        const float p = root * kSize;
        const int i = static_cast<int>(p);
        return t[i] + (t[i + 1] - t[i]) * (p - i);
    }
};
const SrgbLut& srgbLut() {
    static const SrgbLut lut;
    return lut;
}

} // namespace

// --- Tiles & I/O ---
void AstroEditor::Tile::allocate(int width, int height) {
    w = width;
    h = height;
    for (auto& p : c) p.allocate(static_cast<size_t>(w) * h);
    sky.allocate(static_cast<size_t>(w) * h);
}
void AstroEditor::Tile::copyFrom(const Tile& o) {
    allocate(o.w, o.h);
    x0 = o.x0;
    y0 = o.y0;
    scale = o.scale;
    for (int k = 0; k < 3; ++k) std::memcpy(c[k].data(), o.c[k].data(), count() * sizeof(float));
    std::memcpy(sky.data(), o.sky.data(), count() * sizeof(float));
}

bool AstroEditor::open(const std::string& workDir, int proxyLongEdge) {
    close();
    const int fd = ::open((workDir + "/stacked_linear.bin").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    int32_t dims[2] = {0, 0};
    bool ok = fstat(fd, &st) == 0 && ::read(fd, dims, sizeof dims) == static_cast<ssize_t>(sizeof dims);
    ok = ok && dims[0] >= 16 && dims[1] >= 16 && dims[0] <= 40000 && dims[1] <= 40000 &&
         static_cast<uint64_t>(st.st_size) >= sizeof dims + static_cast<uint64_t>(dims[0]) * dims[1] * 3 * sizeof(float);
    if (ok) {
        mMapped = mmap(nullptr, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
        if (mMapped == MAP_FAILED) mMapped = nullptr;
    }
    ::close(fd);
    if (!mMapped) return false;
    mMappedBytes = st.st_size;
    mPixels = reinterpret_cast<const float*>(static_cast<const char*>(mMapped) + sizeof dims);
    mWidth = dims[0];
    mHeight = dims[1];

    mMask = MaskMap{};
    if (FILE* f = std::fopen((workDir + "/sky_mask.map").c_str(), "rb")) {
        int32_t md[2] = {0, 0};
        if (std::fread(md, 4, 2, f) == 2 && md[0] > 0 && md[1] > 0 && md[0] <= 20000 && md[1] <= 20000) {
            mMask.width = md[0];
            mMask.height = md[1];
            mMask.v.resize(static_cast<size_t>(md[0]) * md[1]);
            if (std::fread(mMask.v.data(), 1, mMask.v.size(), f) != mMask.v.size()) mMask = MaskMap{};
        }
        std::fclose(f);
    }

    const int longest = std::max(mWidth, mHeight);
    loadTile(0, 0, mWidth, mHeight, std::max(1, (longest + proxyLongEdge / 2) / proxyLongEdge), mProxy);
    return true;
}

void AstroEditor::close() {
    if (mMapped) munmap(mMapped, mMappedBytes);
    mMapped = nullptr;
    mPixels = nullptr;
    mWidth = mHeight = 0;
    mProxy = Tile{};
    mStageA = Tile{};
    mStageB = Tile{};
    mKeyStats.clear();
    mKeyA.clear();
    mKeyB.clear();
    mHaze.clear();
    mMask = MaskMap{};
}

void AstroEditor::loadTile(int x, int y, int w, int h, int scale, Tile& t) const {
    t.x0 = x;
    t.y0 = y;
    t.scale = scale;
    t.allocate(std::max(1, w / scale), std::max(1, h / scale));
    const float norm = 1.0f / static_cast<float>(scale * scale);
    forRows(t.h, [&](int a, int b) {
        for (int ty = a; ty < b; ++ty) {
            float* __restrict d0 = &t.c[0][static_cast<size_t>(ty) * t.w];
            float* __restrict d1 = &t.c[1][static_cast<size_t>(ty) * t.w];
            float* __restrict d2 = &t.c[2][static_cast<size_t>(ty) * t.w];
            const float* s = mPixels + (static_cast<size_t>(y + ty * scale) * mWidth + x) * 3;
            if (scale == 1) {
                for (int i = 0; i < t.w; ++i) { d0[i] = s[i * 3]; d1[i] = s[i * 3 + 1]; d2[i] = s[i * 3 + 2]; }
                continue;
            }
            std::fill(d0, d0 + t.w, 0.0f);
            std::fill(d1, d1 + t.w, 0.0f);
            std::fill(d2, d2 + t.w, 0.0f);
            for (int r = 0; r < scale; ++r, s += static_cast<size_t>(mWidth) * 3) {
                const float* q = s;
                for (int i = 0; i < t.w; ++i) for (int k = 0; k < scale; ++k, q += 3) { d0[i] += q[0]; d1[i] += q[1]; d2[i] += q[2]; }
            }
            for (int i = 0; i < t.w; ++i) { d0[i] *= norm; d1[i] *= norm; d2[i] *= norm; }
        }
    });
}

void AstroEditor::maskRow(const Tile& t, int y, float* out) const {
    if (mMask.empty()) {
        std::fill(out, out + t.w, 1.0f);
        return;
    }
    const float ny = (t.y0 + (y + 0.5f) * t.scale) / mHeight;
    const float fy = std::clamp(ny * mMask.height - 0.5f, 0.0f, static_cast<float>(mMask.height - 1));
    const int r0 = static_cast<int>(fy), r1 = std::min(r0 + 1, mMask.height - 1);
    const float ty = fy - r0;
    const uint8_t* a = &mMask.v[static_cast<size_t>(r0) * mMask.width];
    const uint8_t* b = &mMask.v[static_cast<size_t>(r1) * mMask.width];
    const float step = static_cast<float>(t.scale) * mMask.width / mWidth;
    const float start = (t.x0 + 0.5f * t.scale) * mMask.width / mWidth - 0.5f;
    for (int x = 0; x < t.w; ++x) {
        const float fx = std::clamp(start + x * step, 0.0f, static_cast<float>(mMask.width - 1));
        const int c0 = static_cast<int>(fx), c1 = std::min(c0 + 1, mMask.width - 1);
        const float tx = fx - c0;
        const float top = a[c0] + (a[c1] - a[c0]) * tx, bot = b[c0] + (b[c1] - b[c0]) * tx;
        out[x] = (top + (bot - top) * ty) * (1.0f / 255.0f);
    }
}

// --- Measurements ---
void AstroEditor::updateStats(const EditParams& p) {
    const std::vector<float> key = {p.lightPollution, p.lpGridSmoothness};
    if (key == mKeyStats) return;
    mKeyStats = key;
    mStats = SkyStats{};

    // Light-pollution map: a low percentile per cell ignores stars and most nebulosity.
    std::array<bool, kGridX * kGridY> known{};
    std::vector<float> maskLine(mProxy.w), vals[3];
    for (int cy = 0; cy < kGridY; ++cy) for (int cx = 0; cx < kGridX; ++cx) {
        const int xa = cx * mProxy.w / kGridX, xb = (cx + 1) * mProxy.w / kGridX, ya = cy * mProxy.h / kGridY, yb = (cy + 1) * mProxy.h / kGridY;
        for (auto& v : vals) v.clear();
        int seen = 0;
        for (int y = ya; y < yb; y += 5) {
            maskRow(mProxy, y, maskLine.data());
            for (int x = xa + (y / 5 % 5); x < xb; x += 5) {
                ++seen;
                if (maskLine[x] < 0.95f) continue;
                const size_t i = static_cast<size_t>(y) * mProxy.w + x;
                for (int c = 0; c < 3; ++c) vals[c].push_back(mProxy.c[c][i]);
            }
        }
        if (vals[0].size() < 30 || vals[0].size() * 5 < static_cast<size_t>(seen)) continue;
        known[cy * kGridX + cx] = true;
        for (int c = 0; c < 3; ++c) mStats.grid[c][cy * kGridX + cx] = std::max(0.0f, percentile(vals[c], 0.20f));
    }
    // Cells below the horizon take their value from the nearest sky instead of reading as black.
    for (bool changed = true; changed;) {
        changed = false;
        const auto was = known;
        for (int y = 0; y < kGridY; ++y) for (int x = 0; x < kGridX; ++x) {
            if (was[y * kGridX + x]) continue;
            float sum[3] = {0, 0, 0};
            int n = 0;
            for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, ny = y + dy;
                if (nx < 0 || ny < 0 || nx >= kGridX || ny >= kGridY || !was[ny * kGridX + nx]) continue;
                for (int c = 0; c < 3; ++c) sum[c] += mStats.grid[c][ny * kGridX + nx];
                ++n;
            }
            if (!n) continue;
            for (int c = 0; c < 3; ++c) mStats.grid[c][y * kGridX + x] = sum[c] / n;
            known[y * kGridX + x] = true;
            changed = true;
        }
    }
    const int passes = static_cast<int>(std::lround(p.lpGridSmoothness * 6.0f));
    for (int c = 0; c < 3; ++c) {
        float* g = mStats.grid[c];
        for (int pass = 0; pass < passes; ++pass) {
            float t[kGridX * kGridY];
            for (int y = 0; y < kGridY; ++y) for (int x = 0; x < kGridX; ++x) {
                float s = 0;
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                    s += g[std::clamp(y + dy, 0, kGridY - 1) * kGridX + std::clamp(x + dx, 0, kGridX - 1)] * static_cast<float>((2 - std::abs(dx)) * (2 - std::abs(dy)));
                }
                t[y * kGridX + x] = s / 16.0f;
            }
            std::memcpy(g, t, sizeof t);
        }
        mStats.keep[c] = *std::min_element(g, g + kGridX * kGridY) * 0.2f;
    }

    // Sky floor and colour cast after removal
    Tile t;
    t.copyFrom(mProxy);
    weighSky(t);
    removeLightPollution(t, p);
    std::vector<float> lum;
    for (auto& v : vals) v.clear();
    const int stepY = std::max(1, t.h / 97), stepX = std::max(1, t.w / 113);
    for (int y = 0; y < t.h; y += stepY) {
        maskRow(t, y, maskLine.data());
        for (int x = (y / stepY) % stepX; x < t.w; x += stepX) {
            if (maskLine[x] < 0.95f) continue;
            const size_t i = static_cast<size_t>(y) * t.w + x;
            for (int c = 0; c < 3; ++c) vals[c].push_back(t.c[c][i]);
            lum.push_back(kR * t.c[0][i] + kG * t.c[1][i] + kB * t.c[2][i]);
        }
    }
    mStats.skyLum = percentile(lum, 0.5f);
    float level[3];
    for (int c = 0; c < 3; ++c) level[c] = percentile(vals[c], 0.25f);
    const float target = std::min({level[0], level[1], level[2]});
    for (int c = 0; c < 3; ++c) mStats.cast[c] = level[c] - target;
}

EditParams AstroEditor::autoParams() {
    EditParams p;
    if (!isOpen()) return p;

    // How uneven is the sky? A strong gradient needs strong removal; a flat one should be left alone.
    p.lightPollution = 1.0f;
    updateStats(p);
    float lo = 1e9f, hi = 0.0f;
    for (float v : mStats.grid[1]) { lo = std::min(lo, v); hi = std::max(hi, v); }
    p.lightPollution = std::clamp(0.55f + 0.6f * (hi - lo) / std::max(hi, 1e-5f), 0.55f, 0.95f);
    updateStats(p);

    Tile t;
    t.copyFrom(mProxy);
    weighSky(t);
    removeLightPollution(t, p);
    neutralise(t, p);
    std::vector<float> sky, ground, line(t.w);
    for (int y = 0; y < t.h; y += 5) {
        maskRow(t, y, line.data());
        for (int x = y % 7; x < t.w; x += 7) {
            const size_t i = static_cast<size_t>(y) * t.w + x;
            const float l = kR * t.c[0][i] + kG * t.c[1][i] + kB * t.c[2][i];
            if (line[x] > 0.95f) sky.push_back(l); else if (line[x] < 0.05f) ground.push_back(l);
        }
    }
    const float p10 = percentile(sky, 0.10f), p50 = percentile(sky, 0.50f);
    p.blackPoint = std::clamp(p10 - 1.2f * (p50 - p10), 0.0f, 0.25f);

    // Pick the stretch that puts the median sky at a dark but open grey (about 0.17 on screen).
    const float mid = std::max(1e-5f, p50 - p.blackPoint);
    constexpr float kTarget = 0.024f;
    auto shown = [&](float stretch, float gain) {
        const float s = std::asinh(mid * gain * stretch) / std::asinh(stretch);
        return s / (1 + p.highlightProtect * s) * (1 + p.highlightProtect);
    };
    float a = 1.0f, b = 80.0f;
    for (int i = 0; i < 30; ++i) { const float m = 0.5f * (a + b); (shown(m, 1.0f) < kTarget ? a : b) = m; }
    p.asinhStretch = std::round(b * 10) / 10;
    float gain = 1.0f;
    while (shown(p.asinhStretch, gain) < kTarget * 0.97f && gain < 16.0f) gain *= 1.05f;
    while (shown(p.asinhStretch, gain) > kTarget * 1.03f && gain > 0.13f) gain /= 1.05f;
    p.exposure = std::clamp(std::round(std::log2(gain) * 20) / 20, -3.0f, 4.0f);
    p.nebulaHazeBoost = 0.45f;
    p.contrast = 0.05f;
    p.saturation = 1.25f;

    // Lift a dark foreground towards the sky, but leave it darker than the sky.
    if (ground.size() > 200) p.groundLift = std::clamp(std::round(std::log2(std::max(1e-6f, 0.55f * mid) / std::max(1e-6f, percentile(ground, 0.5f))) * 10) / 10, 0.0f, 2.5f);

    // Star shape measured at full resolution
    std::vector<Star> stars;
    FrameQuality q;
    detectStarsAndQuality(mPixels, mWidth, mHeight, mMask.empty() ? nullptr : &mMask, QualityThresholds{}, stars, q);
    if (stars.size() >= 10) {
        const float fwhm = q.medianFwhm * std::max(mWidth, mHeight) / 4000.0f; // back to stack pixels
        // Below about two pixels wide, a star's shape mostly reflects the pixel grid, not trailing.
        const float ecc = fwhm > 2.2f ? q.medianEccentricity : 0.0f;
        p.deconvRadius = std::clamp(fwhm / 2.35482f * std::sqrt(2.0f / (2.0f - ecc * ecc)), 0.6f, 6.0f);
        p.deconvEllipticity = ecc > 0.45f ? std::min(ecc, 0.85f) : 0.0f;
        const float deg = q.medianAngleRad * 180.0f / 3.14159265f;
        p.deconvAngleDeg = deg < 0 ? deg + 180.0f : deg;
        const bool soft = fwhm > 3.2f || p.deconvEllipticity > 0.0f;
        p.deconvStrength = soft ? 0.50f : 0.25f;
        p.deconvIterations = soft ? 8 : 5;
    }
    return p;
}

// --- Pipeline stages ---
void AstroEditor::skyModelRow(const Tile& t, int c, int y, float* out) const {
    const float fy = std::clamp((t.y0 + (y + 0.5f) * t.scale) / mHeight * kGridY - 0.5f, 0.0f, kGridY - 1.0f);
    const int r0 = static_cast<int>(fy), r1 = std::min(r0 + 1, kGridY - 1);
    const float ty = fy - r0;
    float knots[kGridX + 1];
    for (int k = 0; k < kGridX; ++k) knots[k] = mStats.grid[c][r0 * kGridX + k] * (1 - ty) + mStats.grid[c][r1 * kGridX + k] * ty;
    knots[kGridX] = knots[kGridX - 1];
    const float step = static_cast<float>(t.scale) * kGridX / mWidth, start = (t.x0 + 0.5f * t.scale) * kGridX / mWidth - 0.5f;
    for (int x = 0; x < t.w; ++x) {
        const float fx = std::clamp(start + x * step, 0.0f, kGridX - 1.0f);
        const int k = static_cast<int>(fx);
        out[x] = knots[k] + (knots[k + 1] - knots[k]) * (fx - k);
    }
}

// The mask edge is soft and only roughly on the horizon. Inside that soft band a pixel's own brightness
// decides: as bright as the sky behind it means sky. Otherwise the ridge line gets a glowing or black rim.
void AstroEditor::weighSky(Tile& t) const {
    forRows(t.h, [&](int y0, int y1) {
        std::vector<float> model[3] = {std::vector<float>(t.w), std::vector<float>(t.w), std::vector<float>(t.w)};
        for (int y = y0; y < y1; ++y) {
            float* __restrict m = &t.sky[static_cast<size_t>(y) * t.w];
            maskRow(t, y, m);
            if (mMask.empty()) continue;
            bool band = false;
            for (int x = 0; x < t.w && !band; ++x) band = m[x] > 0.004f && m[x] < 0.996f;
            if (!band) continue;
            for (int c = 0; c < 3; ++c) skyModelRow(t, c, y, model[c].data());
            const size_t row = static_cast<size_t>(y) * t.w;
            for (int x = 0; x < t.w; ++x) {
                if (m[x] <= 0.004f || m[x] >= 0.996f) continue;
                const float l = kR * t.c[0][row + x] + kG * t.c[1][row + x] + kB * t.c[2][row + x];
                const float behind = kR * model[0][x] + kG * model[1][x] + kB * model[2][x];
                const float s = std::clamp((l / std::max(behind, 1e-5f) - 0.40f) / 0.30f, 0.0f, 1.0f);
                const float byLook = s * s * (3.0f - 2.0f * s), trust = std::clamp((m[x] - 0.75f) * 4.0f, 0.0f, 1.0f);
                m[x] = byLook + (m[x] - byLook) * trust;
            }
        }
    });
}

void AstroEditor::removeLightPollution(Tile& t, const EditParams& p) const {
    if (p.lightPollution <= 0.01f) return;
    forRows(t.h, [&](int y0, int y1) {
        std::vector<float> glow(t.w);
        for (int y = y0; y < y1; ++y) {
            const float* __restrict weight = &t.sky[static_cast<size_t>(y) * t.w];
            for (int c = 0; c < 3; ++c) {
                skyModelRow(t, c, y, glow.data());
                float* __restrict d = &t.c[c][static_cast<size_t>(y) * t.w];
                const float keep = mStats.keep[c];
                for (int x = 0; x < t.w; ++x) d[x] -= p.lightPollution * weight[x] * std::max(0.0f, glow[x] - keep);
            }
        }
    });
}

// Richardson-Lucy on luminance, with a damped ratio and a gate that leaves the sky background alone.
void AstroEditor::deconvolve(Tile& t, const EditParams& p) const {
    if (p.deconvStrength <= 0.01f || p.deconvIterations <= 0) return;
    const float sigma = std::clamp(p.deconvRadius, 0.6f, 6.0f) / t.scale;
    if (sigma < 0.45f) return; // finer than this view can show; visible at 1:1 and in the export

    const size_t n = t.count();
    const Psf psf(sigma, std::clamp(p.deconvEllipticity, 0.0f, 0.85f), p.deconvAngleDeg);
    Buffer<float> lum, est, conv, corr;
    for (auto* b : {&lum, &est, &conv, &corr}) b->allocate(n);
    luminance(t.c, t.w, t.h, lum.data());
    const float floorL = std::max(mStats.skyLum, 1e-4f), eps = std::max(0.002f, floorL * 0.5f);
    auto each = [&](auto&& fn) {
        forRows(t.h, [&](int y0, int y1) { fn(static_cast<size_t>(y0) * t.w, static_cast<size_t>(y1) * t.w); });
    };
    each([&](size_t a, size_t b) { for (size_t i = a; i < b; ++i) est[i] = lum[i] = std::max(lum[i], 0.0f); });

    // A centred Gaussian is its own mirror image, so the same kernel serves both convolutions.
    for (int it = 0; it < std::clamp(p.deconvIterations, 1, 12); ++it) {
        psf.apply(est.data(), conv.data(), t.w, t.h);
        each([&](size_t a, size_t b) {
            for (size_t i = a; i < b; ++i) conv[i] = std::min(std::max((lum[i] + eps) / (conv[i] + eps), 0.4f), 2.5f);
        });
        psf.apply(conv.data(), corr.data(), t.w, t.h);
        each([&](size_t a, size_t b) { for (size_t i = a; i < b; ++i) est[i] *= corr[i]; });
    }
    const float strength = std::clamp(p.deconvStrength, 0.0f, 1.0f), lo = floorL * 1.15f, inv = 1.0f / std::max(0.01f, floorL * 2.0f);
    each([&](size_t a, size_t b) {
        float* __restrict c0 = t.c[0].data();
        float* __restrict c1 = t.c[1].data();
        float* __restrict c2 = t.c[2].data();
        for (size_t i = a; i < b; ++i) {
            const float l = std::max(lum[i], 1e-5f);
            const float gate = std::min(std::max((l - lo) * inv, 0.0f), 1.0f);
            const float k = std::min(std::max(1.0f + (est[i] / l - 1.0f) * strength * gate, 0.5f), 3.0f);
            c0[i] *= k; c1[i] *= k; c2[i] *= k;
        }
    });
}

void AstroEditor::neutralise(Tile& t, const EditParams& p) const {
    if (!p.autoNeutralizeBg) return;
    forRows(t.h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* __restrict weight = &t.sky[static_cast<size_t>(y) * t.w];
            for (int c = 0; c < 3; ++c) {
                float* __restrict d = &t.c[c][static_cast<size_t>(y) * t.w];
                for (int x = 0; x < t.w; ++x) d[x] -= mStats.cast[c] * weight[x];
            }
        }
    });
}

void AstroEditor::tone(Tile& t, const EditParams& p) const {
    const float gain = std::exp2(p.exposure), ground = std::exp2(p.groundLift);
    const float wr = 1.0f + p.temperature * 0.35f, wg = 1.0f - p.tint * 0.25f, wb = 1.0f - p.temperature * 0.35f;
    const float bp = std::clamp(p.blackPoint, 0.0f, 0.4f);
    const float s = std::max(0.001f, p.asinhStretch), norm = 1.0f / std::asinh(s);
    const float invGamma = 1.0f / std::clamp(p.midtoneGamma, 0.25f, 3.0f);
    // Colour is preserved by scaling all channels with one factor that depends on luminance alone.
    const LogLut factor([&](float l) {
        float v = p.asinhStretch > 0.05f ? std::asinh(l * s) * norm : l;
        if (p.highlightProtect > 0.01f) v = v / (1.0f + p.highlightProtect * v) * (1.0f + p.highlightProtect);
        return std::pow(std::clamp(v, 0.0f, 1.0f), invGamma) / l;
    });
    forRows(t.h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* __restrict weight = &t.sky[static_cast<size_t>(y) * t.w];
            const size_t row = static_cast<size_t>(y) * t.w;
            float* __restrict R = &t.c[0][row];
            float* __restrict G = &t.c[1][row];
            float* __restrict B = &t.c[2][row];
            for (int x = 0; x < t.w; ++x) {
                const float m = weight[x], black = bp * m, k = gain * (m + (1.0f - m) * ground);
                float r = std::max(0.0f, (R[x] * wr - black) * k);
                float g = std::max(0.0f, (G[x] * wg - black) * k);
                float b = std::max(0.0f, (B[x] * wb - black) * k);
                g -= std::max(0.0f, g - 0.5f * (r + b)) * p.scnrGreen;
                const float l = kR * r + kG * g + kB * b;
                const float f = l > 1e-7f ? factor(l) : 0.0f;
                r *= f; g *= f; b *= f;
                const float top = std::max(std::max(r, g), std::max(b, 1.0f)), inv = 1.0f / top;
                R[x] = r * inv; G[x] = g * inv; B[x] = b * inv;
            }
        }
    });
}

void AstroEditor::reduceStars(Tile& t, const EditParams& p) const {
    if (p.starReduction <= 0.01f) return;
    // The neighbourhood is a fixed fraction of the picture so every zoom level shrinks stars alike.
    const int rad = std::clamp(static_cast<int>(std::lround(std::max(mWidth, mHeight) / 1600.0f / t.scale)), 1, 6);
    const size_t n = t.count();
    Buffer<float> lum, low, mean;
    for (auto* b : {&lum, &low, &mean}) b->allocate(n);
    luminance(t.c, t.w, t.h, lum.data());
    const int w = t.w, h = t.h;
    forRows(h, [&](int y0, int y1) { // column minimum / sum, then the same along the row
        std::vector<float> mn(w + 2 * rad), sm(w + 2 * rad);
        const float norm = 1.0f / static_cast<float>((2 * rad + 1) * (2 * rad + 1));
        for (int y = y0; y < y1; ++y) {
            float* __restrict a = mn.data() + rad;
            float* __restrict b = sm.data() + rad;
            for (int k = -rad; k <= rad; ++k) {
                const float* __restrict s = &lum[static_cast<size_t>(std::clamp(y + k, 0, h - 1)) * w];
                if (k == -rad) for (int x = 0; x < w; ++x) { a[x] = s[x]; b[x] = s[x]; }
                else for (int x = 0; x < w; ++x) { a[x] = std::min(a[x], s[x]); b[x] += s[x]; }
            }
            for (int k = 1; k <= rad; ++k) { a[-k] = a[0]; b[-k] = b[0]; a[w - 1 + k] = a[w - 1]; b[w - 1 + k] = b[w - 1]; }
            float* __restrict lo = &low[static_cast<size_t>(y) * w];
            float* __restrict av = &mean[static_cast<size_t>(y) * w];
            for (int k = -rad; k <= rad; ++k) {
                const float* sa = a + k;
                const float* sb = b + k;
                if (k == -rad) for (int x = 0; x < w; ++x) { lo[x] = sa[x]; av[x] = sb[x]; }
                else for (int x = 0; x < w; ++x) { lo[x] = std::min(lo[x], sa[x]); av[x] += sb[x]; }
            }
            for (int x = 0; x < w; ++x) av[x] *= norm;
        }
    });
    const float amount = p.starReduction * 0.7f;
    forRows(h, [&](int y0, int y1) {
        float* __restrict c0 = t.c[0].data();
        float* __restrict c1 = t.c[1].data();
        float* __restrict c2 = t.c[2].data();
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) {
            const float l = std::max(lum[i], 1e-5f);
            const float a = amount * std::min(std::max((l - mean[i]) * 6.0f, 0.0f), 1.0f);
            const float k = 1.0f - a + low[i] / l * a;
            c0[i] *= k; c1[i] *= k; c2[i] *= k;
        }
    });
}

void AstroEditor::buildHazeMap(const Tile& t) {
    const int d = 4;
    mHazeW = std::max(1, t.w / d);
    mHazeH = std::max(1, t.h / d);
    // Averages over sky only, so dark hills do not put a halo on the sky above them.
    std::vector<float> small(static_cast<size_t>(mHazeW) * mHazeH), cover(small.size()), coverBlur(small.size());
    forRows(mHazeH, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) for (int x = 0; x < mHazeW; ++x) {
            float s = 0, m = 0;
            for (int dy = 0; dy < d; ++dy) for (int dx = 0; dx < d; ++dx) {
                const size_t i = static_cast<size_t>(std::min(y * d + dy, t.h - 1)) * t.w + std::min(x * d + dx, t.w - 1);
                s += (kR * t.c[0][i] + kG * t.c[1][i] + kB * t.c[2][i]) * t.sky[i];
                m += t.sky[i];
            }
            small[static_cast<size_t>(y) * mHazeW + x] = s / (d * d);
            cover[static_cast<size_t>(y) * mHazeW + x] = m / (d * d);
        }
    });
    mHaze.resize(small.size());
    const float sigma = std::max(1.0f, std::max(mHazeW, mHazeH) * 0.012f);
    gaussianBlur(small.data(), mHaze.data(), mHazeW, mHazeH, sigma);
    gaussianBlur(cover.data(), coverBlur.data(), mHazeW, mHazeH, sigma);
    for (size_t i = 0; i < mHaze.size(); ++i) mHaze[i] = coverBlur[i] > 0.01f ? mHaze[i] / coverBlur[i] : 0.0f;
}

// Local contrast against the broad surroundings: brings out nebulosity and dust lanes.
void AstroEditor::liftHaze(Tile& t, const EditParams& p) const {
    if (p.nebulaHazeBoost <= 0.01f || mHaze.empty()) return;
    const float boost = p.nebulaHazeBoost * 0.95f;
    // The haze map covers a whole number of proxy cells, which may be a few pixels short of the full frame.
    const float cell = static_cast<float>(4 * mProxy.scale);
    forRows(t.h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float fy = std::clamp((t.y0 + (y + 0.5f) * t.scale) / cell - 0.5f, 0.0f, static_cast<float>(mHazeH - 1));
            const int r0 = static_cast<int>(fy), r1 = std::min(r0 + 1, mHazeH - 1);
            const float ty = fy - r0;
            const float* a = &mHaze[static_cast<size_t>(r0) * mHazeW];
            const float* b = &mHaze[static_cast<size_t>(r1) * mHazeW];
            const size_t row = static_cast<size_t>(y) * t.w;
            float* __restrict R = &t.c[0][row];
            float* __restrict G = &t.c[1][row];
            float* __restrict B = &t.c[2][row];
            const float* __restrict m = &t.sky[row];
            for (int x = 0; x < t.w; ++x) {
                const float fx = std::clamp((t.x0 + (x + 0.5f) * t.scale) / cell - 0.5f, 0.0f, static_cast<float>(mHazeW - 1));
                const int c0 = static_cast<int>(fx), c1 = std::min(c0 + 1, mHazeW - 1);
                const float tx = fx - c0;
                const float top = a[c0] + (a[c1] - a[c0]) * tx, bot = b[c0] + (b[c1] - b[c0]) * tx, around = top + (bot - top) * ty;
                const float l = std::max(kR * R[x] + kG * G[x] + kB * B[x], 1e-5f);
                const float mid = std::min(l * 5.0f, 1.0f) * std::min(std::max((0.85f - l) * 2.5f, 0.0f), 1.0f);
                const float k = std::min(std::max(l + (l - around) * boost * mid * m[x], 0.0f), 1.0f) / l;
                R[x] = std::min(R[x] * k, 1.0f);
                G[x] = std::min(G[x] * k, 1.0f);
                B[x] = std::min(B[x] * k, 1.0f);
            }
        }
    });
}

void AstroEditor::denoise(Tile& t, const EditParams& p) const {
    const bool chroma = p.chromaDenoise > 0.01f, luma = p.lumaDenoise > 0.01f;
    if (!chroma && !luma) return;
    // Noise lives at the full-resolution pixel scale, so radii shrink with the view.
    const float res = std::max(1.0f, std::max(mWidth, mHeight) / 4000.0f) / t.scale;
    const float sc = (1.0f + p.chromaDenoise * 3.0f) * res, sl = (0.8f + p.lumaDenoise * 1.4f) * res;
    const size_t n = t.count();
    Buffer<float> Y, Cb, Cr, Ys, Cbs, Crs;
    for (auto* b : {&Y, &Cb, &Cr}) b->allocate(n);
    auto each = [&](auto&& fn) {
        forRows(t.h, [&](int y0, int y1) { fn(static_cast<size_t>(y0) * t.w, static_cast<size_t>(y1) * t.w); });
    };
    float* __restrict R = t.c[0].data();
    float* __restrict G = t.c[1].data();
    float* __restrict B = t.c[2].data();
    each([&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            const float r = R[i], g = G[i], bl = B[i];
            Y[i] = 0.299f * r + 0.587f * g + 0.114f * bl;
            Cb[i] = -0.168736f * r - 0.331264f * g + 0.5f * bl;
            Cr[i] = 0.5f * r - 0.418688f * g - 0.081312f * bl;
        }
    });
    if (chroma) {
        Cbs.allocate(n);
        Crs.allocate(n);
        gaussianBlur(Cb.data(), Cbs.data(), t.w, t.h, sc);
        gaussianBlur(Cr.data(), Crs.data(), t.w, t.h, sc);
    }
    if (luma) {
        Ys.allocate(n);
        gaussianBlur(Y.data(), Ys.data(), t.w, t.h, sl);
    }
    const float kc = chroma ? p.chromaDenoise : 0.0f, kl = luma ? p.lumaDenoise * 0.7f : 0.0f;
    const float* ys = luma ? Ys.data() : Y.data();
    const float* cbs = chroma ? Cbs.data() : Cb.data();
    const float* crs = chroma ? Crs.data() : Cr.data();
    each([&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            // Smooth low-contrast noise only: exp(-q) as a rational keeps the loop vectorised.
            const float d = Y[i] - ys[i], q = d * d * 400.0f;
            const float flat = 1.0f / (1.0f + q * (1.0f + q * (0.5f + q * 0.16666667f)));
            const float yv = Y[i] - d * kl * flat;
            const float cb = Cb[i] + (cbs[i] - Cb[i]) * kc, cr = Cr[i] + (crs[i] - Cr[i]) * kc;
            R[i] = std::min(std::max(yv + 1.402f * cr, 0.0f), 1.0f);
            G[i] = std::min(std::max(yv - 0.344136f * cb - 0.714136f * cr, 0.0f), 1.0f);
            B[i] = std::min(std::max(yv + 1.772f * cb, 0.0f), 1.0f);
        }
    });
}

// Contrast, saturation, sRGB encoding
void AstroEditor::finish(Tile& t, const EditParams& p) const {
    const SrgbLut& lut = srgbLut();
    const float cf = 1.0f + p.contrast, sat = std::clamp(p.saturation, 0.0f, 2.5f);
    // Pivot at a dark midtone: an astro image has almost nothing at 50 % grey.
    const float pivot = 0.18f;
    forRows(t.h, [&](int y0, int y1) {
        constexpr int kN = 64;
        float root[3][kN];
        for (size_t i = static_cast<size_t>(y0) * t.w, end = static_cast<size_t>(y1) * t.w; i < end; i += kN) {
            const int n = static_cast<int>(std::min<size_t>(kN, end - i));
            const float* __restrict R = &t.c[0][i];
            const float* __restrict G = &t.c[1][i];
            const float* __restrict B = &t.c[2][i];
            for (int k = 0; k < n; ++k) {
                const float l0 = kR * R[k] + kG * G[k] + kB * B[k];
                const float l1 = std::min(std::max(cf >= 1.0f ? l0 * (1.0f + (cf - 1.0f) * (l0 - pivot) / (l0 + pivot)) : pivot + (l0 - pivot) * cf, 0.0f), 1.0f);
                const float m = l1 / std::max(l0, 1e-6f);
                root[0][k] = std::sqrt(std::min(std::max(l1 + (R[k] * m - l1) * sat, 0.0f), 1.0f));
                root[1][k] = std::sqrt(std::min(std::max(l1 + (G[k] * m - l1) * sat, 0.0f), 1.0f));
                root[2][k] = std::sqrt(std::min(std::max(l1 + (B[k] * m - l1) * sat, 0.0f), 1.0f));
            }
            for (int c = 0; c < 3; ++c) for (int k = 0; k < n; ++k) t.c[c][i + k] = lut(root[c][k]);
        }
    });
}

// --- Rendering ---
void AstroEditor::prepare(const EditParams& p) {
    updateStats(p);
    const std::vector<float> keyA = {p.lightPollution, p.lpGridSmoothness, p.deconvStrength, p.deconvRadius, p.deconvEllipticity,
                                     p.deconvAngleDeg, static_cast<float>(p.deconvIterations), p.autoNeutralizeBg ? 1.0f : 0.0f};
    if (keyA != mKeyA) {
        mStageA.copyFrom(mProxy);
        weighSky(mStageA);
        removeLightPollution(mStageA, p);
        deconvolve(mStageA, p);
        neutralise(mStageA, p);
        mKeyA = keyA;
        mKeyB.clear();
    }
    const std::vector<float> keyB = {p.exposure, p.blackPoint, p.asinhStretch, p.midtoneGamma, p.highlightProtect, p.temperature,
                                     p.tint, p.scnrGreen, p.starReduction, p.groundLift};
    if (keyB != mKeyB) {
        mStageB.copyFrom(mStageA);
        tone(mStageB, p);
        reduceStars(mStageB, p);
        buildHazeMap(mStageB);
        mKeyB = keyB;
    }
}

void AstroEditor::renderTile(Tile& t, const EditParams& p) const {
    weighSky(t);
    removeLightPollution(t, p);
    deconvolve(t, p);
    neutralise(t, p);
    tone(t, p);
    reduceStars(t, p);
    liftHaze(t, p);
    denoise(t, p);
    finish(t, p);
}

int AstroEditor::marginFor(const EditParams& p) const {
    const float res = std::max(1.0f, std::max(mWidth, mHeight) / 4000.0f);
    int m = 8;
    if (p.deconvStrength > 0.01f) m += static_cast<int>(std::ceil(p.deconvRadius * 2.7f)) * std::min(2 * p.deconvIterations, 10); // influence fades fast
    if (p.starReduction > 0.01f) m += 6;
    m += static_cast<int>(std::ceil((1.0f + p.chromaDenoise * 3.0f) * res * 2.7f));
    return (m + 7) & ~7;
}

void AstroEditor::toRgba(const Tile& t, int row0, int rows, int col0, int cols, uint8_t* rgba, size_t stride) const {
    ParallelPool::instance().parallelFor(0, rows, [&](int a, int b) {
        for (int y = a; y < b; ++y) {
            const size_t i = static_cast<size_t>(row0 + y) * t.w + col0;
            uint8_t* d = rgba + static_cast<size_t>(y) * stride;
            // Half a level of noise hides 8-bit banding in smooth dark sky. Seeded by position: repeatable.
            uint32_t h = (static_cast<uint32_t>(t.y0 + (row0 + y) * t.scale) + 1) * 2654435761u;
            for (int x = 0; x < cols; ++x) {
                h = h * 1664525u + 1013904223u;
                const float dither = static_cast<float>(h >> 24) * (1.0f / 256.0f);
                for (int c = 0; c < 3; ++c) d[x * 4 + c] = static_cast<uint8_t>(std::min(t.c[c][i + x] * 255.0f + dither, 255.0f));
                d[x * 4 + 3] = 255;
            }
        }
    }, 16);
}

bool AstroEditor::renderProxy(const EditParams& p, uint8_t* rgba, size_t stride, int32_t* hist) {
    if (!isOpen()) return false;
    prepare(p);
    Tile t;
    t.copyFrom(mStageB);
    liftHaze(t, p);
    denoise(t, p);
    finish(t, p);
    toRgba(t, 0, t.h, 0, t.w, rgba, stride);
    if (hist) {
        std::memset(hist, 0, 1024 * sizeof(int32_t));
        for (int y = 0; y < t.h; y += 2) {
            const uint8_t* d = rgba + static_cast<size_t>(y) * stride;
            for (int x = 0; x < t.w; x += 2, d += 8) {
                hist[d[0]]++;
                hist[256 + d[1]]++;
                hist[512 + d[2]]++;
                hist[768 + ((54 * d[0] + 183 * d[1] + 19 * d[2]) >> 8)]++;
            }
        }
    }
    return true;
}

bool AstroEditor::renderRegion(const EditParams& p, int x, int y, int w, int h, int reduce, uint8_t* rgba, size_t stride) {
    if (!isOpen() || reduce < 1 || x < 0 || y < 0 || w < reduce || h < reduce || x + w > mWidth || y + h > mHeight) return false;
    prepare(p);
    const int m = ((marginFor(p) + reduce - 1) / reduce) * reduce;
    const int left = std::min(m, x / reduce * reduce), top = std::min(m, y / reduce * reduce);
    const int right = std::min(m, mWidth - x - w), bottom = std::min(m, mHeight - y - h);
    Tile t;
    loadTile(x - left, y - top, left + w + right, top + h + bottom, reduce, t);
    renderTile(t, p);
    toRgba(t, top / reduce, std::min(h / reduce, t.h - top / reduce), left / reduce, std::min(w / reduce, t.w - left / reduce), rgba, stride);
    return true;
}

bool AstroEditor::forEachStrip(const EditParams& p, const Progress& progress, const StripSink& sink) {
    if (!isOpen()) return false;
    prepare(p);
    const int m = marginFor(p), core = std::max(512, 2 * m);
    Tile t;
    for (int y = 0; y < mHeight; y += core) {
        const int rows = std::min(core, mHeight - y), top = std::min(m, y), bottom = std::min(m, mHeight - y - rows);
        loadTile(0, y - top, mWidth, top + rows + bottom, 1, t);
        renderTile(t, p);
        if (!sink(t, top, rows, y)) return false;
        if (progress && !progress(static_cast<float>(y + rows) / mHeight)) return false;
    }
    return true;
}

bool AstroEditor::exportRgba(const EditParams& p, uint8_t* rgba, size_t stride, const Progress& progress) {
    return forEachStrip(p, progress, [&](const Tile& t, int tileRow, int rows, int y) {
        toRgba(t, tileRow, rows, 0, mWidth, rgba + static_cast<size_t>(y) * stride, stride);
        return true;
    });
}

bool AstroEditor::exportTiff16(const EditParams& p, const std::string& path, const Progress& progress) {
    if (!isOpen()) return false;
    std::unique_ptr<FILE, int (*)(FILE*)> f(std::fopen(path.c_str(), "wb"), std::fclose);
    if (!f) return false;

    // Little-endian baseline TIFF, one uncompressed strip.
    std::vector<uint8_t> head;
    auto u16 = [&](uint32_t v) { head.push_back(v & 255); head.push_back((v >> 8) & 255); };
    auto u32 = [&](uint32_t v) { u16(v & 0xFFFF); u16(v >> 16); };
    const char software[] = "DarkSky Stacker";
    const uint32_t entries = 14, extra = 8 + 2 + entries * 12 + 4;
    const uint32_t bitsAt = extra, resAt = extra + 8, softAt = resAt + 8, pixelsAt = (softAt + sizeof software + 15) & ~15u;
    auto entry = [&](uint32_t tag, uint32_t type, uint32_t count, uint32_t v) { u16(tag); u16(type); u32(count); u32(v); };
    head.push_back('I'); head.push_back('I'); u16(42); u32(8);
    u16(entries);
    entry(256, 4, 1, mWidth);
    entry(257, 4, 1, mHeight);
    entry(258, 3, 3, bitsAt);
    entry(259, 3, 1, 1);
    entry(262, 3, 1, 2);
    entry(273, 4, 1, pixelsAt);
    entry(277, 3, 1, 3);
    entry(278, 4, 1, mHeight);
    entry(279, 4, 1, static_cast<uint32_t>(static_cast<uint64_t>(mWidth) * mHeight * 6));
    entry(282, 5, 1, resAt);
    entry(283, 5, 1, resAt);
    entry(284, 3, 1, 1);
    entry(296, 3, 1, 2);
    entry(305, 2, sizeof software, softAt);
    u32(0);
    u16(16); u16(16); u16(16); u16(0);
    u32(300); u32(1);
    head.insert(head.end(), software, software + sizeof software);
    head.resize(pixelsAt, 0);
    if (std::fwrite(head.data(), 1, head.size(), f.get()) != head.size()) return false;

    std::vector<uint16_t> buf;
    const bool ok = forEachStrip(p, progress, [&](const Tile& t, int tileRow, int rows, int) {
        buf.resize(static_cast<size_t>(rows) * mWidth * 3);
        ParallelPool::instance().parallelFor(0, rows, [&](int a, int b) {
            for (int y = a; y < b; ++y) {
                const size_t i = static_cast<size_t>(tileRow + y) * t.w;
                uint16_t* d = &buf[static_cast<size_t>(y) * mWidth * 3];
                for (int x = 0; x < mWidth; ++x) for (int c = 0; c < 3; ++c) d[x * 3 + c] = static_cast<uint16_t>(static_cast<int>(t.c[c][i + x] * 65535.0f + 0.5f));
            }
        }, 16);
        return std::fwrite(buf.data(), 2, buf.size(), f.get()) == buf.size();
    });
    return ok && std::fflush(f.get()) == 0;
}

} // namespace darksky
