#include "astro_editor.h"
#include "edit_ops.h"
#include "parallel_pool.h"
#include "star_align.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace darksky {

using namespace ops;

// --- Tiles & I/O ---
void AstroEditor::Tile::allocate(int width, int height) {
    w = width;
    h = height;
    for (auto& p : c) p.allocate(static_cast<size_t>(w) * h);
    sky.allocate(static_cast<size_t>(w) * h);
}
void AstroEditor::Tile::place(const Tile& o) {
    allocate(o.w, o.h);
    x0 = o.x0;
    y0 = o.y0;
    scale = o.scale;
}
void AstroEditor::Tile::copyFrom(const Tile& o) {
    place(o);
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

    // Everything after this relies on ordinary pixel values, so a damaged file is turned away here. The first
    // preview has to read the whole file anyway.
    std::atomic<bool> damaged{false};
    forRows(mHeight, [&](int a, int b) {
        const size_t line = static_cast<size_t>(mWidth) * 3;
        for (int y = a; y < b && !damaged; ++y) {
            const char* q = reinterpret_cast<const char*>(mPixels + y * line);
            uint32_t largest = 0;
            for (size_t i = 0; i < line; ++i) {
                uint32_t v;
                std::memcpy(&v, q + i * 4, 4);
                largest = std::max(largest, v & 0x7FFFFFFFu);
            }
            if (largest >= 0x42800000u) damaged = true; // 64: a stack holds values around 0 to 1
        }
    });
    if (damaged) {
        close();
        return false;
    }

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
    loadTile(0, 0, mWidth, mHeight, std::max(1, (longest + proxyLongEdge / 2) / proxyLongEdge), false, mProxy);
    return true;
}

void AstroEditor::close() {
    if (mMapped) munmap(mMapped, mMappedBytes);
    mMapped = nullptr;
    mPixels = nullptr;
    mWidth = mHeight = 0;
    mProxy = Tile{};
    mLinear = Tile{};
    mStarless = Tile{};
    mClean = Tile{};
    mVerdict = Verdict{};
    mSkyToned = Tile{};
    mStarToned = Tile{};
    for (auto* k : {&mKeyLens, &mKeyStats, &mKeyLinear, &mKeyVerdict, &mKeyStarless, &mKeyClean, &mKeyToned}) k->clear();
    for (auto* m : {&mHaze, &mMid, &mRed, &mRough}) *m = SkyMap{};
    mCatalog.clear();
    mCatalogDone = false;
    for (int c = 0; c < 3; ++c) { mRowBand[c].clear(); mColBand[c].clear(); }
    mNoise.clear();
    mMask = MaskMap{};
}

void AstroEditor::loadTile(int x, int y, int w, int h, int scale, bool fixHot, Tile& t) const {
    t.x0 = x;
    t.y0 = y;
    t.scale = scale;
    t.allocate(std::max(1, w / scale), std::max(1, h / scale));
    const float norm = 1.0f / static_cast<float>(scale * scale);
    const int span = t.w * scale;
    forRows(t.h, [&](int a, int b) {
        std::vector<float> fixed(fixHot ? static_cast<size_t>(span) * 3 : 0);
        for (int ty = a; ty < b; ++ty) {
            float* __restrict d0 = &t.c[0][static_cast<size_t>(ty) * t.w];
            float* __restrict d1 = &t.c[1][static_cast<size_t>(ty) * t.w];
            float* __restrict d2 = &t.c[2][static_cast<size_t>(ty) * t.w];
            std::fill(d0, d0 + t.w, 0.0f);
            std::fill(d1, d1 + t.w, 0.0f);
            std::fill(d2, d2 + t.w, 0.0f);
            for (int r = 0; r < scale; ++r) {
                const int sy = y + ty * scale + r;
                const float* s = mPixels + (static_cast<size_t>(sy) * mWidth + x) * 3;
                if (fixHot) {
                    // A pixel that stands far outside its eight neighbours is a sensor fault; a star is wider.
                    std::memcpy(fixed.data(), s, fixed.size() * sizeof(float));
                    if (sy > 0 && sy < mHeight - 1) {
                        const ptrdiff_t up = -static_cast<ptrdiff_t>(mWidth) * 3, down = static_cast<ptrdiff_t>(mWidth) * 3;
                        for (int i = x > 0 ? 0 : 3, end = (x + span < mWidth ? span : span - 1) * 3; i < end; ++i) {
                            const float* q = s + i;
                            const float n[8] = {q[up - 3], q[up], q[up + 3], q[-3], q[3], q[down - 3], q[down], q[down + 3]};
                            float lo = n[0], hi = n[0], sum = n[0];
                            for (int k = 1; k < 8; ++k) { lo = std::min(lo, n[k]); hi = std::max(hi, n[k]); sum += n[k]; }
                            const float mean = sum * 0.125f;
                            if (*q - mean > 4.0f * (hi - mean) + 1e-5f || mean - *q > 4.0f * (mean - lo) + 1e-5f) fixed[i] = mean;
                        }
                    }
                    s = fixed.data();
                }
                if (scale == 1) for (int i = 0; i < t.w; ++i) { d0[i] = s[i * 3]; d1[i] = s[i * 3 + 1]; d2[i] = s[i * 3 + 2]; }
                else for (int i = 0; i < t.w; ++i) for (int k = 0; k < scale; ++k, s += 3) { d0[i] += s[0]; d1[i] += s[1]; d2[i] += s[2]; }
            }
            if (scale > 1) for (int i = 0; i < t.w; ++i) { d0[i] *= norm; d1[i] *= norm; d2[i] *= norm; }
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
void AstroEditor::updateStats(const EditParams& p, const std::vector<float>& lensKey) {
    std::vector<float> key = lensKey;
    key.insert(key.end(), {p.lightPollution, p.lpGridSmoothness});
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
        mStats.rawSky += *std::max_element(g, g + kGridX * kGridY) / 3.0f;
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
    mStats.darkSky = target;
}

EditParams AstroEditor::autoParams() {
    EditParams p;
    if (!isOpen()) return p;

    // How uneven is the sky? A strong gradient needs strong removal; a flat one should be left alone.
    p.lightPollution = 1.0f;
    updateStats(p, mKeyLens);
    float lo = 1e9f, hi = 0.0f;
    for (float v : mStats.grid[1]) { lo = std::min(lo, v); hi = std::max(hi, v); }
    p.lightPollution = std::clamp(0.55f + 0.6f * (hi - lo) / std::max(hi, 1e-5f), 0.55f, 0.95f);
    updateStats(p, mKeyLens);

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
    p.starReduction = 0.25f;
    // A dense field drowns the Milky Way in specks: keep about 4000 stars, the brightest ones
    ensureCatalog();
    const double listed = static_cast<double>(mCatalog.stars().size());
    if (listed > 4000.0) p.starThin = static_cast<float>(std::round((1.0 - std::log(4000.0) / std::log(listed)) / 0.85 * 100.0) / 100.0);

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
                const float ratio = l / std::max(behind, 1e-5f), byLook = smoothstep(0.40f, 0.70f, ratio), trust = std::clamp((m[x] - 0.75f) * 4.0f, 0.0f, 1.0f);
                // A pixel half hill and half sky holds half the sky's light: never count it as more sky than that
                m[x] = std::min(byLook + (m[x] - byLook) * trust, std::max(0.0f, ratio * 1.04f));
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
    if (p.deconvStrength <= 0.01f || p.deconvIterations < 1.0f) return;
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
    for (int it = 0; it < std::clamp(static_cast<int>(p.deconvIterations), 1, 12); ++it) {
        psf.apply(est.data(), conv.data(), t.w, t.h, [&](size_t a, size_t b) {
            const float* __restrict l = lum.data();
            float* __restrict q = conv.data();
            for (size_t i = a; i < b; ++i) q[i] = std::min(std::max((l[i] + eps) / (q[i] + eps), 0.4f), 2.5f);
        });
        psf.apply(conv.data(), corr.data(), t.w, t.h, [&](size_t a, size_t b) {
            const float* __restrict q = corr.data();
            float* __restrict e = est.data();
            for (size_t i = a; i < b; ++i) e[i] *= q[i];
        });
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
    if (p.autoNeutralizeBg < 0.5f) return;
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

// --- Lens and sensor faults ---
void AstroEditor::measureBanding() {
    if (!mRowBand[0].empty()) return;
    // The median of a row, less the medians around it, is the offset that row was read out with. Sky only.
    auto profile = [&](int lines, int length, auto&& valueAt, auto&& skyAt, std::vector<float> (&out)[3]) {
        for (auto& v : out) v.assign(lines, 0.0f);
        std::vector<uint8_t> valid(lines, 0);
        const int step = std::max(1, length / 1500);
        ParallelPool::instance().parallelFor(0, lines, [&](int a, int b) {
            std::vector<float> v[3];
            for (int i = a; i < b; ++i) {
                for (auto& k : v) k.clear();
                for (int j = i % step; j < length; j += step) {
                    if (!skyAt(i, j)) continue;
                    const float* q = valueAt(i, j);
                    for (int c = 0; c < 3; ++c) v[c].push_back(q[c]);
                }
                if (v[0].size() < 200) continue;
                valid[i] = 1;
                for (int c = 0; c < 3; ++c) out[c][i] = percentile(v[c], 0.45f);
            }
        }, 8);
        constexpr int kSpan = 24;
        for (auto& v : out) {
            std::vector<float> around, res(lines, 0.0f);
            for (int i = 0; i < lines; ++i) {
                if (!valid[i]) continue;
                around.clear();
                for (int k = -kSpan; k <= kSpan; ++k) if (i + k >= 0 && i + k < lines && i - k >= 0 && i - k < lines && valid[i + k] && valid[i - k]) around.push_back(v[i + k]);
                if (around.size() > kSpan) res[i] = v[i] - percentile(around, 0.5f);
            }
            v.swap(res);
        }
    };
    const bool all = mMask.empty();
    profile(mHeight, mWidth, [&](int y, int x) { return mPixels + (static_cast<size_t>(y) * mWidth + x) * 3; },
            [&](int y, int x) { return all || mMask.sample((x + 0.5f) / mWidth, (y + 0.5f) / mHeight) > 0.95f; }, mRowBand);
    profile(mWidth, mHeight, [&](int x, int y) { return mPixels + (static_cast<size_t>(y) * mWidth + x) * 3; },
            [&](int x, int y) { return all || mMask.sample((x + 0.5f) / mWidth, (y + 0.5f) / mHeight) > 0.95f; }, mColBand);
}

void AstroEditor::correctLens(Tile& t, const EditParams& p) const {
    const bool band = p.banding > 0.01f && !mRowBand[0].empty(), corners = std::fabs(p.vignetteFix) > 0.005f;
    if (!band && !corners) return;
    const float cx = mWidth * 0.5f, cy = mHeight * 0.5f, inv = 1.0f / (cx * cx + cy * cy);
    std::vector<float> cols[3];
    auto average = [&](const std::vector<float>& v, int at) {
        float s = 0.0f;
        for (int k = 0; k < t.scale; ++k) s += v[std::min<size_t>(at + k, v.size() - 1)];
        return s / t.scale * p.banding;
    };
    if (band) for (int c = 0; c < 3; ++c) {
        cols[c].resize(t.w);
        for (int x = 0; x < t.w; ++x) cols[c][x] = average(mColBand[c], t.x0 + x * t.scale);
    }
    forRows(t.h, [&](int y0, int y1) {
        std::vector<float> mask(t.w);
        for (int y = y0; y < y1; ++y) {
            const size_t row = static_cast<size_t>(y) * t.w;
            if (band) {
                maskRow(t, y, mask.data());
                for (int c = 0; c < 3; ++c) {
                    const float off = average(mRowBand[c], t.y0 + y * t.scale);
                    float* __restrict d = &t.c[c][row];
                    for (int x = 0; x < t.w; ++x) d[x] -= (off + cols[c][x]) * mask[x];
                }
            }
            if (corners) {
                const float dy = t.y0 + (y + 0.5f) * t.scale - cy;
                for (int x = 0; x < t.w; ++x) {
                    const float dx = t.x0 + (x + 0.5f) * t.scale - cx, r2 = (dx * dx + dy * dy) * inv;
                    const float g = 1.0f + p.vignetteFix * r2 * (1.0f + 0.8f * r2);
                    t.c[0][row + x] *= g; t.c[1][row + x] *= g; t.c[2][row + x] *= g;
                }
            }
        }
    });
}

// --- Stretch ---
namespace {

// Generalised hyperbolic stretch (Payne & Cranfield): strongest around `focus`, shaped by b.
struct Hyperbolic {
    double d, b, focus, lo, span;
    Hyperbolic(double strength, double shape, double at) : d(strength), b(shape), focus(at), lo(0), span(1) {
        lo = raw(0.0);
        span = std::max(raw(1.0) - lo, 1e-9);
    }
    double half(double x) const { // x >= 0
        if (std::fabs(b + 1.0) < 1e-4) return std::log1p(d * x);
        if (std::fabs(b) < 1e-4) return 1.0 - std::exp(-d * x);
        if (b < 0) return (1.0 - std::pow(1.0 - b * d * x, (b + 1.0) / b)) / (b + 1.0);
        return 1.0 - std::pow(1.0 + b * d * x, -1.0 / b);
    }
    double raw(double x) const { return x >= focus ? half(x - focus) : -half(focus - x); }
    double operator()(double x) const { return (raw(x) - lo) / span; }
};

} // namespace

void AstroEditor::tone(Tile& t, const EditParams& p) const {
    const float gain = std::exp2(p.exposure), ground = std::exp2(p.groundLift);
    const float wr = (1.0f + p.temperature * 0.35f) * p.wbRed, wg = 1.0f - p.tint * 0.25f, wb = (1.0f - p.temperature * 0.35f) * p.wbBlue;
    const float gr = 1.0f + p.groundWarmth * 0.35f, gb = 1.0f - p.groundWarmth * 0.35f;
    const float bp = std::clamp(p.blackPoint, 0.0f, 0.4f);
    const float s = std::max(0.001f, p.asinhStretch), norm = 1.0f / std::asinh(s);
    const float invGamma = 1.0f / std::clamp(p.midtoneGamma, 0.25f, 3.0f), white = 1.0f / std::clamp(p.whitePoint, 0.05f, 1.0f);

    // Switching the kind of stretch keeps the sky as bright as it was and changes everything around it.
    const float sky = std::clamp((mStats.skyLum - bp) * gain, 1e-4f, 0.5f);
    const double shape = std::clamp(p.ghsShape, -4.0f, 12.0f), focus = std::clamp(p.ghsFocus * sky, 0.0f, 0.9f);
    double strength = 0.0;
    if (p.stretchType > 0.5f && p.asinhStretch > 0.05f) {
        const double want = std::asinh(sky * s) * norm;
        double a = 0.0, b = 14.0; // log of the strength
        for (int i = 0; i < 40; ++i) {
            const double m = 0.5 * (a + b);
            (Hyperbolic(std::expm1(m), shape, focus)(sky) < want ? a : b) = m;
        }
        strength = std::expm1(b);
    }
    const Hyperbolic hyper(std::max(strength, 1e-6), shape, focus);
    // Colour is preserved by scaling all channels with one factor that depends on luminance alone.
    const LogLut factor([&](float l) {
        float v = strength > 0.0 ? static_cast<float>(hyper(std::min(l, 1.0f))) : p.asinhStretch > 0.05f ? std::asinh(l * s) * norm : l;
        v = std::max(v, 0.0f);
        if (p.highlightProtect > 0.01f) v = v / (1.0f + p.highlightProtect * v) * (1.0f + p.highlightProtect);
        return std::pow(std::clamp(v * white, 0.0f, 1.0f), invGamma) / l;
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
                float r = std::max(0.0f, (R[x] * wr * (gr + (1.0f - gr) * m) - black) * k);
                float g = std::max(0.0f, (G[x] * wg - black) * k);
                float b = std::max(0.0f, (B[x] * wb * (gb + (1.0f - gb) * m) - black) * k);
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

// --- The neural network ---
namespace {
std::mutex gNetMutex;
std::shared_ptr<const SkyNet> gNet;
std::shared_ptr<const SkyNet> net() {
    std::lock_guard<std::mutex> lock(gNetMutex);
    return gNet;
}
} // namespace

void AstroEditor::setNet(std::shared_ptr<const SkyNet> n) {
    std::lock_guard<std::mutex> lock(gNetMutex);
    gNet = std::move(n);
}
bool AstroEditor::hasNet() { return net() != nullptr; }
bool AstroEditor::wantsNet(const EditParams& p) { return (p.aiStars > 0.5f || p.aiNoise > 0.5f) && hasNet(); }

// The network was trained on pictures where the sky sits at zero and the noise always has the same size.
// curve() in ml/skies.py is the same function.
void AstroEditor::askNet(const Tile& t, Verdict& v) const {
    const std::shared_ptr<const SkyNet> brain = net();
    const auto found = mNoise.find(t.scale);
    if (!brain || found == mNoise.end()) return;
    float power = 0.0f;
    for (float l : found->second.luma) power += l * l;
    const float middle = mStats.darkSky, sigma = std::max({std::sqrt(power) / 0.61f, 0.004f * mStats.rawSky, 1e-6f}); // 0.61: noise of one channel to that of their mean
    const float unit = 6.0f * sigma, inv = 1.0f / unit;
    const size_t n = t.count();
    // The foreground is not its business: leave out rows without any sky, apart from a little context
    const auto hasSky = [&](int y) { const float* m = &t.sky[static_cast<size_t>(y) * t.w]; return std::any_of(m, m + t.w, [](float k) { return k > 0.02f; }); };
    int top = 0, bottom = t.h;
    while (top < bottom && !hasSky(top)) ++top;
    while (bottom > top && !hasSky(bottom - 1)) --bottom;
    const bool anySky = bottom > top;
    top = std::max(0, top - 32) & ~15; // in step with the network's coarsest cells
    bottom = std::min(t.h, bottom + 32);
    Buffer<float> in[3], stars[3], noise[3];
    for (auto* set : {in, stars, noise}) for (int c = 0; c < 3; ++c) set[c].zeroed(n);
    auto each = [&](auto&& fn) { forRows(t.h, [&](int y0, int y1) { for (int c = 0; c < 3; ++c) fn(c, static_cast<size_t>(y0) * t.w, static_cast<size_t>(y1) * t.w); }); };
    each([&](int c, size_t a, size_t b) { for (size_t i = a; i < b; ++i) in[c][i] = std::asinh((t.c[c][i] - middle) * inv) * (1.0f / 6.0f); });
    const size_t at = static_cast<size_t>(top) * t.w;
    const float* const from[3] = {in[0].data() + at, in[1].data() + at, in[2].data() + at};
    float* const s[3] = {stars[0].data() + at, stars[1].data() + at, stars[2].data() + at};
    float* const g[3] = {noise[0].data() + at, noise[1].data() + at, noise[2].data() + at};
    if (anySky) brain->run(from, t.w, bottom - top, s, g);
    for (int c = 0; c < 3; ++c) { v.bare[c].allocate(n); v.clean[c].allocate(n); }
    each([&](int c, size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            const float y = in[c][i] - std::max(stars[c][i], 0.0f);
            v.bare[c][i] = std::sinh(std::min(std::max(y * 6.0f, -20.0f), 20.0f)) * unit + middle;
            v.clean[c][i] = std::sinh(std::min(std::max((y - noise[c][i]) * 6.0f, -20.0f), 20.0f)) * unit + middle;
        }
    });
    rebuildUnderStars(t, v);
}

void AstroEditor::takeOffNoise(Tile& t, const Verdict& v, const EditParams& p) const {
    if (p.aiNoise < 0.5f || v.empty()) {
        denoise(t, p);
        return;
    }
    EditParams land = p; // the network looks after the sky, the wavelets keep the foreground
    land.lumaDenoise = land.chromaDenoise = 0.0f;
    denoise(t, land);
    const float luma = std::clamp(p.lumaDenoise, 0.0f, 1.0f), chroma = std::clamp(p.chromaDenoise, 0.0f, 1.0f);
    std::vector<uint8_t> healed(p.heal.empty() ? 0 : t.count(), 0); // these hold no original noise
    if (!healed.empty()) markHealed(t, p, static_cast<float>(std::max(mWidth, mHeight)), 0, t.h, [&](size_t i) { healed[i] = 1; });
    forRows(t.h, [&](int y0, int y1) {
        for (size_t i = static_cast<size_t>(y0) * t.w; i < static_cast<size_t>(y1) * t.w; ++i) {
            if (!healed.empty() && healed[i]) continue;
            float d[3];
            for (int c = 0; c < 3; ++c) d[c] = (t.c[c][i] - v.clean[c][i]) * t.sky[i];
            const float grey = 0.25f * (d[0] + d[2]) + 0.5f * d[1];
            for (int c = 0; c < 3; ++c) t.c[c][i] -= grey * luma + (d[c] - grey) * chroma;
        }
    });
}

// --- Rendering ---
void AstroEditor::linearStages(Tile& t, const EditParams& p) const {
    weighSky(t);
    removeLightPollution(t, p);
    deconvolve(t, p);
    neutralise(t, p);
    // With stars in the picture, their skirts look like large-scale detail and stop the sky around them from
    // being cleaned. When the stars are lifted off, noise is dealt with afterwards.
    if (!splits(p)) denoise(t, p);
}

void AstroEditor::prepare(const EditParams& p, int scale) {
    const std::vector<float> lens = {p.vignetteFix, p.banding, p.hotPixels > 0.5f ? 1.0f : 0.0f};
    if (p.banding > 0.01f) measureBanding();
    if (lens != mKeyLens) {
        const std::vector<float> neutral = {0.0f, 0.0f, 0.0f};
        if (!(mKeyLens.empty() && lens == neutral)) loadTile(0, 0, mWidth, mHeight, mProxy.scale, lens[2] > 0.0f, mProxy);
        correctLens(mProxy, p);
        mKeyLens = lens;
    }
    updateStats(p, mKeyLens);
    if (splits(p)) ensureCatalog();
    measureNoise(scale);
    measureNoise(mProxy.scale);

    const bool split = splits(p);
    const std::vector<float> noiseKey = {p.chromaDenoise, p.lumaDenoise, p.groundDenoise, p.aiNoise > 0.5f ? 1.0f : 0.0f};
    std::vector<float> key = mKeyLens;
    key.insert(key.end(), {p.lightPollution, p.lpGridSmoothness, p.deconvStrength, p.deconvRadius, p.deconvEllipticity, p.deconvAngleDeg,
                           p.deconvIterations, p.autoNeutralizeBg, split ? 1.0f : 0.0f});
    if (!split) key.insert(key.end(), noiseKey.begin(), noiseKey.end());
    if (key != mKeyLinear) {
        mLinear.copyFrom(mProxy);
        linearStages(mLinear, p);
        mKeyLinear = key;
        mKeyVerdict.clear();
        mKeyStarless.clear();
    }
    key = {wantsNet(p) ? 1.0f : 0.0f};
    if (key != mKeyVerdict) {
        if (wantsNet(p)) askNet(mLinear, mVerdict);
        else mVerdict = Verdict{};
        mKeyVerdict = key;
        mKeyStarless.clear();
    }
    key = {split ? 1.0f : 0.0f, p.aiStars > 0.5f ? 1.0f : 0.0f};
    for (const HealStroke& s : p.heal) key.insert(key.end(), {s.x0, s.y0, s.x1, s.y1, s.r});
    if (key != mKeyStarless) {
        if (split) liftStars(mLinear, p, mVerdict, mStarless);
        mKeyStarless = key;
        mKeyClean.clear();
    }
    if (noiseKey != mKeyClean) {
        if (split) {
            mClean.copyFrom(mStarless);
            takeOffNoise(mClean, mVerdict, p);
        }
        mKeyClean = noiseKey;
        mKeyToned.clear();
    }
    key = {p.exposure, p.blackPoint, p.asinhStretch, p.midtoneGamma, p.highlightProtect, p.temperature, p.tint, p.scnrGreen, p.groundLift, p.groundWarmth,
           p.stretchType, p.ghsShape, p.ghsFocus, p.whitePoint, p.wbRed, p.wbBlue, p.starAmount, p.starThin, p.starBrightness, p.starHalo, p.starRound,
           p.starSaturation, p.starColour, p.defringe, p.starReduction, p.groundDetail > 0.01f ? 1.0f : 0.0f};
    if (key != mKeyToned) {
        if (split) {
            shapeStars(mLinear, mStarless, mClean, p, mStarToned);
            mSkyToned.copyFrom(mClean);
            tone(mStarToned, p);
        } else mSkyToned.copyFrom(mLinear);
        tone(mSkyToned, p);
        if (split) starScreen(mStarToned, mSkyToned);
        buildMaps(mSkyToned, p);
        mKeyToned = key;
    }
}

void AstroEditor::renderTile(Tile& t, const EditParams& p) const {
    correctLens(t, p);
    linearStages(t, p);
    if (splits(p)) {
        Tile sky, clean, stars;
        Verdict verdict;
        if (wantsNet(p)) askNet(t, verdict);
        liftStars(t, p, verdict, sky);
        clean.copyFrom(sky);
        takeOffNoise(clean, verdict, p);
        shapeStars(t, sky, clean, p, stars);
        sky = std::move(clean);
        tone(stars, p);
        tone(sky, p);
        starScreen(stars, sky);
        shapeSky(sky, p);
        combine(sky, stars, p);
        t = std::move(sky);
    } else {
        tone(t, p);
        shapeSky(t, p);
    }
    addStarLight(t, p);
    finish(t, p);
}

int AstroEditor::marginFor(const EditParams& p) const {
    int m = 40;
    if (p.deconvStrength > 0.01f) m += static_cast<int>(std::ceil(p.deconvRadius * 2.7f)) * std::min(2 * static_cast<int>(p.deconvIterations), 10); // influence fades fast
    if (wantsNet(p)) m += 96;
    if (splits(p)) {
        float wide = mCatalog.maxReach();
        for (const HealStroke& s : p.heal) wide = std::max(wide, s.r * std::max(mWidth, mHeight) * 1.5f);
        m += static_cast<int>(wide * 1.5f);
    }
    return m;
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

bool AstroEditor::renderProxy(const EditParams& wanted, uint8_t* rgba, size_t stride, int32_t* hist) {
    if (!isOpen()) return false;
    const EditParams p = wanted.clean();
    prepare(p, mProxy.scale);
    Tile t;
    t.copyFrom(mSkyToned);
    shapeSky(t, p);
    if (splits(p)) combine(t, mStarToned, p);
    addStarLight(t, p);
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

bool AstroEditor::renderRegion(const EditParams& wanted, int x, int y, int w, int h, int reduce, uint8_t* rgba, size_t stride) {
    if (!isOpen() || reduce < 1 || x < 0 || y < 0 || w < reduce || h < reduce || w > mWidth - x || h > mHeight - y) return false;
    return renderRows(wanted.clean(), reduce, x, y, w / reduce * reduce, h / reduce * reduce, nullptr, [&](const uint16_t* rgb, int row, int rows) {
        const int cols = w / reduce;
        for (int r = 0; r < rows; ++r) {
            uint8_t* d = rgba + static_cast<size_t>(row + r) * stride;
            const uint16_t* s = rgb + static_cast<size_t>(r) * cols * 3;
            uint32_t n = (static_cast<uint32_t>(y + (row + r) * reduce) + 1) * 2654435761u;
            for (int i = 0; i < cols; ++i) {
                n = n * 1664525u + 1013904223u;
                for (int c = 0; c < 3; ++c) d[i * 4 + c] = static_cast<uint8_t>(std::min<uint32_t>((s[i * 3 + c] * 255u + (n >> 16)) >> 16, 255u));
                d[i * 4 + 3] = 255;
            }
        }
        return true;
    });
}

// --- Colour from the picture itself ---
void AstroEditor::ensureCatalog() {
    if (mCatalogDone || !isOpen()) return;
    mCatalog.build(mPixels, mWidth, mHeight, mMask.empty() ? nullptr : &mMask);
    mCatalogDone = true;
}
int AstroEditor::starCount() {
    ensureCatalog();
    return static_cast<int>(mCatalog.stars().size());
}
bool AstroEditor::balanceFromStars(float& red, float& blue) {
    ensureCatalog();
    if (mCatalog.stars().size() < 50) return false;
    mCatalog.neutralGains(red, blue);
    return true;
}
bool AstroEditor::balanceFromPoint(const EditParams& wanted, float x, float y, float radius, float& red, float& blue) {
    if (!isOpen() || !ordinary(x) || !ordinary(y) || !ordinary(radius)) return false;
    const EditParams p = wanted.clean();
    prepare(p, mProxy.scale);
    const Tile& t = splits(p) ? mClean : mLinear;
    const float cx = x / t.scale, cy = y / t.scale, r = std::max(2.0f, radius / t.scale);
    std::vector<float> v[3];
    for (int j = std::max(0, static_cast<int>(cy - r)); j <= std::min(t.h - 1, static_cast<int>(cy + r)); ++j) {
        for (int i = std::max(0, static_cast<int>(cx - r)); i <= std::min(t.w - 1, static_cast<int>(cx + r)); ++i) {
            for (int c = 0; c < 3; ++c) v[c].push_back(t.c[c][static_cast<size_t>(j) * t.w + i]);
        }
    }
    if (v[0].size() < 9) return false;
    const float mr = percentile(v[0], 0.5f), mg = percentile(v[1], 0.5f), mb = percentile(v[2], 0.5f);
    if (mr < 1e-5f || mg < 1e-5f || mb < 1e-5f) return false;
    red = std::clamp(mg * (1.0f - p.tint * 0.25f) / (mr * (1.0f + p.temperature * 0.35f)), 0.4f, 2.5f);
    blue = std::clamp(mg * (1.0f - p.tint * 0.25f) / (mb * (1.0f - p.temperature * 0.35f)), 0.4f, 2.5f);
    return true;
}

} // namespace darksky
