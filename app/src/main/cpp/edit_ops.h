#pragma once

// Filters and curves shared by the editor's stages. Internal to the editor.

#include "image_types.h"
#include "parallel_pool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace darksky {
namespace ops {

constexpr float kR = 0.2126f, kG = 0.7152f, kB = 0.0722f;

inline float percentile(std::vector<float>& v, float p) {
    if (v.empty()) return 0.0f;
    const size_t i = static_cast<size_t>(std::clamp(p, 0.0f, 1.0f) * (v.size() - 1));
    std::nth_element(v.begin(), v.begin() + i, v.end());
    return v[i];
}

template <typename Fn>
void forRows(int h, Fn&& fn) { ParallelPool::instance().parallelFor(0, h, std::forward<Fn>(fn), 8); }

inline void luminance(const Buffer<float> (&c)[3], int w, int h, float* out) {
    forRows(h, [&](int y0, int y1) {
        const float* __restrict r = c[0].data();
        const float* __restrict g = c[1].data();
        const float* __restrict b = c[2].data();
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) out[i] = kR * r[i] + kG * g[i] + kB * b[i];
    });
}

inline std::vector<float> gaussianKernel(float sigma) { // half kernel, k[0] is the centre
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
// then(first, last) runs on each finished row while it is still in the cache.
template <typename Then>
void gaussianBlur(const float* src, float* dst, int w, int h, float sigma, Then&& then) {
    if (sigma < 0.3f) {
        std::memcpy(dst, src, static_cast<size_t>(w) * h * sizeof(float));
        then(0, static_cast<size_t>(w) * h);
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
            then(static_cast<size_t>(y) * w, static_cast<size_t>(y + 1) * w);
        }
    });
}
inline void gaussianBlur(const float* src, float* dst, int w, int h, float sigma) {
    gaussianBlur(src, dst, w, h, sigma, [](size_t, size_t) {});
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

    template <typename Then>
    void apply(const float* src, float* dst, int w, int h, Then&& then) const {
        if (round) {
            gaussianBlur(src, dst, w, h, sigma, then);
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
                then(static_cast<size_t>(y) * w, static_cast<size_t>(y + 1) * w);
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
inline const SrgbLut& srgbLut() {
    static const SrgbLut lut;
    return lut;
}


inline float smoothstep(float lo, float hi, float v) {
    const float t = std::min(std::max((v - lo) / (hi - lo), 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Repeatable noise: the same pixel of the picture always gets the same value, whatever tile it is in.
inline uint32_t hash2(int x, int y) {
    uint32_t h = static_cast<uint32_t>(x) * 0x9E3779B1u ^ static_cast<uint32_t>(y) * 0x85EBCA77u;
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    return h ^ (h >> 15);
}
// Roughly normal, from the four bytes of a hash: sum of uniforms
inline float hashNormal(uint32_t h) {
    const int s = static_cast<int>(h & 255) + static_cast<int>((h >> 8) & 255) + static_cast<int>((h >> 16) & 255) + static_cast<int>(h >> 24);
    return (static_cast<float>(s) - 510.0f) * (1.0f / 147.8f);
}

// Calls mark(index) for each pixel of rows [ya, yb) under a healing stroke.
template <typename Tile, typename Mark>
void markHealed(const Tile& t, const EditParams& p, float edge, int ya, int yb, Mark&& mark) {
    const float inv = 1.0f / t.scale;
    for (const HealStroke& s : p.heal) {
        const float x0 = (s.x0 * edge - t.x0) * inv, y0 = (s.y0 * edge - t.y0) * inv, x1 = (s.x1 * edge - t.x0) * inv, y1 = (s.y1 * edge - t.y0) * inv;
        const float r = std::max(0.8f, s.r * edge * inv), dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
        const int top = static_cast<int>(std::max<float>(static_cast<float>(ya), std::min(y0, y1) - r)), bottom = static_cast<int>(std::min<float>(static_cast<float>(yb), std::max(y0, y1) + r + 1));
        const int left = static_cast<int>(std::max(0.0f, std::min(x0, x1) - r)), right = static_cast<int>(std::min<float>(static_cast<float>(t.w), std::max(x0, x1) + r + 1));
        for (int y = top; y < bottom; ++y) for (int x = left; x < right; ++x) {
            const float u = len2 > 0 ? std::clamp(((x - x0) * dx + (y - y0) * dy) / len2, 0.0f, 1.0f) : 0.0f;
            const float ex = x - x0 - u * dx, ey = y - y0 - u * dy;
            if (ex * ex + ey * ey <= r * r) mark(static_cast<size_t>(y) * t.w + x);
        }
    }
}

} // namespace ops
} // namespace darksky
