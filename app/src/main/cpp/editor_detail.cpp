#include "astro_editor.h"
#include "edit_ops.h"

namespace darksky {

using namespace ops;

namespace {

// One step of the a trous wavelet transform: a 5-tap B3 spline with holes, both ways.
void spline(const float* src, float* dst, int w, int h, int step) {
    forRows(h, [&](int y0, int y1) {
        std::vector<float> line(static_cast<size_t>(w) + 4 * step);
        float* __restrict v = line.data() + 2 * step;
        for (int y = y0; y < y1; ++y) {
            auto at = [&](int k) { return src + static_cast<size_t>(std::clamp(y + k * step, 0, h - 1)) * w; };
            const float *__restrict a = at(-2), *__restrict b = at(-1), *__restrict c = at(0), *__restrict d = at(1), *__restrict e = at(2);
            for (int x = 0; x < w; ++x) v[x] = 0.0625f * (a[x] + e[x]) + 0.25f * (b[x] + d[x]) + 0.375f * c[x];
            for (int i = 1; i <= 2 * step; ++i) { v[-i] = v[0]; v[w - 1 + i] = v[w - 1]; }
            float* __restrict o = dst + static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) o[x] = 0.0625f * (v[x - 2 * step] + v[x + 2 * step]) + 0.25f * (v[x - step] + v[x + step]) + 0.375f * v[x];
        }
    });
}

// Sum of three neighbours each way, divided by nine
void box3(const float* src, float* dst, int w, int h) {
    forRows(h, [&](int y0, int y1) {
        std::vector<float> line(static_cast<size_t>(w) + 2);
        float* __restrict v = line.data() + 1;
        for (int y = y0; y < y1; ++y) {
            const float* __restrict a = src + static_cast<size_t>(std::max(0, y - 1)) * w;
            const float* __restrict b = src + static_cast<size_t>(y) * w;
            const float* __restrict c = src + static_cast<size_t>(std::min(h - 1, y + 1)) * w;
            for (int x = 0; x < w; ++x) v[x] = a[x] + b[x] + c[x];
            v[-1] = v[0];
            v[w] = v[w - 1];
            float* __restrict o = dst + static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) o[x] = (v[x - 1] + v[x] + v[x + 1]) * (1.0f / 9.0f);
        }
    });
}

} // namespace

// Noise per wavelet scale, from the quietest of twelve patches of sky at this zoom level.
void AstroEditor::measureNoise(int scale) {
    if (mNoise.count(scale)) return;
    Noise out;
    std::vector<float> luma[kLevels], chroma[kLevels];
    const int side = std::min(160, std::min(mWidth, mHeight) / scale);
    for (int k = 0; k < 24 && side >= 48; ++k) {
        const float fx = (k % 6 + 0.5f) / 6.0f, fy = (k / 6 + 0.5f) / 4.0f;
        if (!mMask.empty() && mMask.sample(fx, fy) < 0.95f) continue;
        Tile t;
        loadTile(std::clamp(static_cast<int>(fx * mWidth) - side * scale / 2, 0, mWidth - side * scale), std::clamp(static_cast<int>(fy * mHeight) - side * scale / 2, 0, mHeight - side * scale),
                 side * scale, side * scale, scale, false, t);
        const size_t n = t.count();
        Buffer<float> a, b;
        a.allocate(n);
        b.allocate(n);
        for (int kind = 0; kind < 2; ++kind) {
            for (size_t i = 0; i < n; ++i) a[i] = kind ? t.c[0][i] - t.c[1][i] : 0.25f * (t.c[0][i] + t.c[2][i]) + 0.5f * t.c[1][i];
            for (int l = 0; l < kLevels; ++l) {
                spline(a.data(), b.data(), side, side, 1 << l);
                std::vector<float> d;
                d.reserve(n / 2);
                for (size_t i = l % 2; i < n; i += 2) d.push_back(std::fabs(a[i] - b[i]));
                (kind ? chroma : luma)[l].push_back(percentile(d, 0.5f) * 1.4826f);
                std::swap(a, b);
            }
        }
    }
    for (int l = 0; l < kLevels; ++l) {
        out.luma[l] = percentile(luma[l], 0.2f);
        out.chroma[l] = percentile(chroma[l], 0.2f);
    }
    mNoise[scale] = out;
}

// Wavelet noise removal in linear light. At each scale, detail no stronger than the measured noise is taken
// out; detail that stands above it (stars, ridges, dust edges) is left alone.
void AstroEditor::denoise(Tile& t, const EditParams& p) const {
    const float ground = std::clamp(p.groundDenoise, 0.0f, 1.0f), luma = std::clamp(p.lumaDenoise, 0.0f, 1.0f), chroma = std::clamp(p.chromaDenoise, 0.0f, 1.0f);
    if (luma <= 0.01f && chroma <= 0.01f && ground <= 0.01f) return;
    const auto found = mNoise.find(t.scale);
    if (found == mNoise.end()) return;
    const Noise& noise = found->second;
    const size_t n = t.count();
    const float sky = std::max(mStats.rawSky, 1e-5f);

    Buffer<float> Y, U, V, photon, next;
    for (auto* b : {&Y, &U, &V, &photon, &next}) b->allocate(n);
    float* __restrict R = t.c[0].data();
    float* __restrict G = t.c[1].data();
    float* __restrict B = t.c[2].data();
    auto each = [&](auto&& fn) { forRows(t.h, [&](int y0, int y1) { fn(static_cast<size_t>(y0) * t.w, static_cast<size_t>(y1) * t.w); }); };
    each([&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            Y[i] = 0.25f * (R[i] + B[i]) + 0.5f * G[i];
            U[i] = R[i] - G[i];
            V[i] = B[i] - G[i];
        }
    });
    box3(Y.data(), photon.data(), t.w, t.h);
    // Photon noise grows with the light, so the threshold follows the local brightness (squared here)
    each([&](size_t a, size_t b) { for (size_t i = a; i < b; ++i) photon[i] = std::max(0.25f, 1.0f + std::max(photon[i], 0.0f) / sky); });

    const int w = t.w, h = t.h;
    auto clean = [&](Buffer<float>& plane, const float* sigma, float amount, float strict, int levels) {
        for (int l = 0; l < levels; ++l) {
            const int step = 1 << l;
            const float limit = sigma[l] * sigma[l] * strict;
            // Everything for one scale in a single sweep: only three rows of detail are alive at a time, so the
            // work stays in the cache instead of streaming whole planes through memory again and again.
            forRows(h, [&](int y0, int y1) {
                std::vector<float> line(static_cast<size_t>(w) + 4 * step), detail[3], square[3], sum(static_cast<size_t>(w) + 2);
                for (auto& v : detail) v.resize(w);
                for (auto& v : square) v.resize(w);
                auto fill = [&](int y) { // detail of row y at this scale, and its square
                    const int row = std::clamp(y, 0, h - 1), slot = ((y % 3) + 3) % 3;
                    auto at = [&](int k) { return &plane[static_cast<size_t>(std::clamp(row + k * step, 0, h - 1)) * w]; };
                    const float *__restrict a = at(-2), *__restrict b = at(-1), *__restrict c = at(0), *__restrict d = at(1), *__restrict e = at(2);
                    float* __restrict v = line.data() + 2 * step;
                    for (int x = 0; x < w; ++x) v[x] = 0.0625f * (a[x] + e[x]) + 0.25f * (b[x] + d[x]) + 0.375f * c[x];
                    for (int i = 1; i <= 2 * step; ++i) { v[-i] = v[0]; v[w - 1 + i] = v[w - 1]; }
                    float* __restrict o = detail[slot].data();
                    float* __restrict q = square[slot].data();
                    for (int x = 0; x < w; ++x) {
                        o[x] = c[x] - (0.0625f * (v[x - 2 * step] + v[x + 2 * step]) + 0.25f * (v[x - step] + v[x + step]) + 0.375f * v[x]);
                        q[x] = o[x] * o[x];
                    }
                };
                fill(y0 - 1);
                fill(y0);
                for (int y = y0; y < y1; ++y) {
                    fill(y + 1);
                    float* __restrict v = sum.data() + 1;
                    const float *__restrict s0 = square[0].data(), *__restrict s1 = square[1].data(), *__restrict s2 = square[2].data();
                    for (int x = 0; x < w; ++x) v[x] = s0[x] + s1[x] + s2[x];
                    v[-1] = v[0];
                    v[w] = v[w - 1];
                    const size_t row = static_cast<size_t>(y) * w;
                    const float* __restrict m = &t.sky[row];
                    const float* __restrict ph = &photon[row];
                    const float* __restrict src = &plane[row];
                    const float* __restrict d = detail[((y % 3) + 3) % 3].data();
                    float* __restrict out = &next[row];
                    for (int x = 0; x < w; ++x) {
                        const float take = ground + (amount - ground) * m[x], energy = (v[x - 1] + v[x] + v[x + 1]) * (1.0f / 9.0f) + 1e-20f;
                        const float keep = std::max(0.0f, 1.0f - limit * ph[x] / energy);
                        out[x] = src[x] - d[x] * take * (1.0f - keep);
                    }
                }
            });
            std::swap(plane, next);
        }
    };
    if (luma > 0.01f || ground > 0.01f) clean(Y, noise.luma, luma, 2.2f + 1.6f * luma, 4);
    if (chroma > 0.01f || ground > 0.01f) {
        clean(U, noise.chroma, chroma, 4.0f + 5.0f * chroma, kLevels);
        clean(V, noise.chroma, chroma, 4.0f + 5.0f * chroma, kLevels);
    }
    each([&](size_t a, size_t b) {
        for (size_t i = a; i < b; ++i) {
            const float g = Y[i] - 0.25f * (U[i] + V[i]);
            R[i] = g + U[i];
            G[i] = g;
            B[i] = g + V[i];
        }
    });
}

void AstroEditor::SkyMap::row(const Tile& t, int y, float* out) const {
    const float fy = std::clamp((t.y0 + (y + 0.5f) * t.scale) / cell - 0.5f, 0.0f, static_cast<float>(h - 1));
    const int r0 = static_cast<int>(fy), r1 = std::min(r0 + 1, h - 1);
    const float ty = fy - r0;
    const float* a = &v[static_cast<size_t>(r0) * w];
    const float* b = &v[static_cast<size_t>(r1) * w];
    const float start = (t.x0 + 0.5f * t.scale) / cell - 0.5f, step = static_cast<float>(t.scale) / cell;
    for (int x = 0; x < t.w; ++x) {
        const float fx = std::min(std::max(start + x * step, 0.0f), static_cast<float>(w - 1));
        const int c0 = static_cast<int>(fx), c1 = std::min(c0 + 1, w - 1);
        const float tx = fx - c0, top = a[c0] + (a[c1] - a[c0]) * tx, bottom = b[c0] + (b[c1] - b[c0]) * tx;
        out[x] = top + (bottom - top) * ty;
    }
}

// Smooth maps of the stretched, starless sky at three sizes. Sky and ground are averaged separately, so dark
// hills do not put a halo on the sky above them.
void AstroEditor::buildMaps(const Tile& t, const EditParams& p) {
    auto build = [&](SkyMap& map, int shrink, float sigmaFraction, bool sky, auto&& value) {
        map.w = std::max(1, t.w / shrink);
        map.h = std::max(1, t.h / shrink);
        map.cell = shrink * t.scale;
        const size_t n = static_cast<size_t>(map.w) * map.h;
        std::vector<float> small(n), cover(n), soft(n);
        forRows(map.h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) for (int x = 0; x < map.w; ++x) {
                float s = 0, m = 0;
                for (int dy = 0; dy < shrink; ++dy) for (int dx = 0; dx < shrink; ++dx) {
                    const size_t i = static_cast<size_t>(std::min(y * shrink + dy, t.h - 1)) * t.w + std::min(x * shrink + dx, t.w - 1);
                    const float k = sky ? t.sky[i] : 1.0f - t.sky[i];
                    s += value(i) * k;
                    m += k;
                }
                small[static_cast<size_t>(y) * map.w + x] = s;
                cover[static_cast<size_t>(y) * map.w + x] = m;
            }
        });
        map.v.resize(n);
        const float sigma = std::max(0.8f, std::max(map.w, map.h) * sigmaFraction);
        gaussianBlur(small.data(), map.v.data(), map.w, map.h, sigma);
        gaussianBlur(cover.data(), soft.data(), map.w, map.h, sigma);
        const float least = 0.01f * shrink * shrink;
        for (size_t i = 0; i < n; ++i) map.v[i] = soft[i] > least ? map.v[i] / soft[i] : 0.0f;
    };
    auto lum = [&](size_t i) { return kR * t.c[0][i] + kG * t.c[1][i] + kB * t.c[2][i]; };
    build(mHaze, 4, 0.012f, true, lum);
    build(mMid, 2, 0.0030f, true, lum);
    build(mRed, 4, 0.0035f, true, [&](size_t i) { return t.c[0][i] - std::max(t.c[1][i], t.c[2][i]); });
    if (p.groundDetail > 0.01f) build(mRough, 2, 0.004f, false, lum);
    else mRough = SkyMap{};
    std::vector<float> levels;
    for (float v : mHaze.v) if (v > 0.0f) levels.push_back(v);
    mHazeRef = std::max(0.02f, percentile(levels, 0.6f));
}

// Everything that shapes nebulae, dust and the Milky Way. The stars are elsewhere while this happens.
void AstroEditor::shapeSky(Tile& t, const EditParams& p) const {
    const bool haze = p.nebulaHazeBoost > 0.01f, medium = std::fabs(p.structure) > 0.01f, dust = p.darkLanes > 0.01f, core = p.coreRecover > 0.01f, red = p.redNebula > 0.01f;
    const bool fine = std::fabs(p.fineDetail) > 0.01f, rough = p.groundDetail > 0.01f && !mRough.v.empty();
    if (!(haze || medium || dust || core || red || fine || rough) || mHaze.v.empty()) return;
    Buffer<float> l0, soft;
    if (fine) {
        l0.allocate(t.count());
        soft.allocate(t.count());
        luminance(t.c, t.w, t.h, l0.data());
        gaussianBlur(l0.data(), soft.data(), t.w, t.h, std::max(0.7f, 1.6f * std::max(1.0f, std::max(mWidth, mHeight) / 4000.0f) / t.scale));
    }
    const float boost = p.nebulaHazeBoost * 0.95f, e = 0.004f;
    forRows(t.h, [&](int y0, int y1) {
        std::vector<float> wide(t.w), mid(t.w), glow(t.w), land(t.w);
        for (int y = y0; y < y1; ++y) {
            const size_t row = static_cast<size_t>(y) * t.w;
            mHaze.row(t, y, wide.data());
            if (medium || dust) mMid.row(t, y, mid.data());
            if (red) mRed.row(t, y, glow.data());
            if (rough) mRough.row(t, y, land.data());
            float* __restrict R = &t.c[0][row];
            float* __restrict G = &t.c[1][row];
            float* __restrict B = &t.c[2][row];
            const float* __restrict m = &t.sky[row];
            for (int x = 0; x < t.w; ++x) {
                const float l = std::max(kR * R[x] + kG * G[x] + kB * B[x], 1e-5f);
                float v = l;
                if (haze) {
                    const float room = std::min(l * 5.0f, 1.0f) * std::min(std::max((0.85f - l) * 2.5f, 0.0f), 1.0f);
                    v += (l - wide[x]) * boost * room * m[x];
                }
                if (fine) v += (l0[row + x] - soft[row + x]) * p.fineDetail * 1.5f * m[x];
                float k = 1.0f;
                if (medium || dust) {
                    const float ratio = std::log((mid[x] + e) / (wide[x] + e));
                    k += (std::exp(ratio * (p.structure * 1.4f + (ratio < 0.0f ? p.darkLanes * 1.6f : 0.0f))) - 1.0f) * m[x];
                }
                if (core && wide[x] > mHazeRef) k *= 1.0f + (std::pow(mHazeRef / wide[x], p.coreRecover * 0.75f) - 1.0f) * m[x];
                if (rough) k *= 1.0f + (std::pow((l + e) / (land[x] + e), p.groundDetail * 0.8f) - 1.0f) * (1.0f - m[x]);
                k *= std::min(std::max(v, 0.0f), 1.0f) / l;
                float r = R[x] * k, g = G[x] * k, b = B[x] * k;
                if (red) {
                    const float amount = p.redNebula * smoothstep(0.03f, 0.35f, glow[x] / (wide[x] + e)) * m[x];
                    r *= 1.0f + 0.7f * amount;
                    g *= 1.0f - 0.15f * amount;
                    b *= 1.0f - 0.05f * amount;
                }
                R[x] = std::min(r, 1.0f);
                G[x] = std::min(g, 1.0f);
                B[x] = std::min(b, 1.0f);
            }
        }
    });
}

} // namespace darksky
