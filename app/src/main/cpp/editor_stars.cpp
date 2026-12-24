#include "astro_editor.h"
#include "edit_ops.h"

namespace darksky {

using namespace ops;

namespace {

constexpr int kFillLevels = 7;

// Fills masked pixels from their surroundings by averaging valid pixels into ever coarser images and
// reading the result back. weight: 1 = valid, 0 = to be filled. Channels are interleaved, `n` per pixel.
struct Pyramid {
    struct Level { int w = 0, h = 0; Buffer<float> v; };
    std::vector<Level> levels;
    int n = 0;

    void allocate(int w, int h, int channels) {
        n = channels;
        levels.resize(kFillLevels + 1);
        for (auto& l : levels) {
            l.w = w; l.h = h;
            l.v.allocate(static_cast<size_t>(w) * h * n);
            w = (w + 1) / 2; h = (h + 1) / 2;
        }
    }
    // The last channel is the weight; the others are already multiplied by it.
    void pull(int from) {
        for (size_t k = from; k < levels.size(); ++k) {
            const Level& a = levels[k - 1];
            Level& b = levels[k];
            forRows(b.h, [&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    const float* s0 = &a.v[static_cast<size_t>(y * 2) * a.w * n];
                    const float* s1 = &a.v[static_cast<size_t>(std::min(y * 2 + 1, a.h - 1)) * a.w * n];
                    float* d = &b.v[static_cast<size_t>(y) * b.w * n];
                    for (int x = 0; x < b.w; ++x, d += n) {
                        const int i = x * 2 * n, j = std::min(x * 2 + 1, a.w - 1) * n;
                        for (int c = 0; c < n; ++c) d[c] = s0[i + c] + s0[j + c] + s1[i + c] + s1[j + c];
                        const float w = d[n - 1];
                        if (w > 1.0f) for (int c = 0; c < n; ++c) d[c] /= w; // enough evidence: weight becomes 1
                    }
                }
            });
        }
    }
    // Afterwards every level down to `to` holds plain values, holes filled.
    void push(int to) {
        Level& top = levels.back();
        for (size_t i = 0; i < top.v.size(); i += n) {
            const float w = top.v[i + n - 1];
            for (int c = 0; c < n; ++c) top.v[i + c] = w > 1e-6f ? top.v[i + c] / w : 0.0f;
        }
        for (int k = static_cast<int>(levels.size()) - 2; k >= to; --k) {
            Level& a = levels[k];
            const Level& b = levels[k + 1];
            forRows(a.h, [&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    // Bilinear with the coarse pixel centres at 0.5, 2.5, ...
                    const int r0 = std::max(0, (y - 1) >> 1), r1 = std::min(b.h - 1, (y + 1) >> 1);
                    const float wy0 = y & 1 ? 0.75f : 0.25f;
                    const float* p = &b.v[static_cast<size_t>(r0) * b.w * n];
                    const float* q = &b.v[static_cast<size_t>(r1) * b.w * n];
                    float* d = &a.v[static_cast<size_t>(y) * a.w * n];
                    for (int x = 0; x < a.w; ++x, d += n) {
                        const float w = std::min(d[n - 1], 1.0f);
                        if (w >= 1.0f) continue;
                        const int c0 = std::max(0, (x - 1) >> 1) * n, c1 = std::min(b.w - 1, (x + 1) >> 1) * n;
                        const float wx0 = x & 1 ? 0.75f : 0.25f;
                        const float w00 = wy0 * wx0, w01 = wy0 * (1 - wx0), w10 = (1 - wy0) * wx0, w11 = (1 - wy0) * (1 - wx0);
                        for (int c = 0; c < n - 1; ++c) d[c] += (1.0f - w) * (p[c0 + c] * w00 + p[c1 + c] * w01 + q[c0 + c] * w10 + q[c1 + c] * w11);
                        d[n - 1] = 1.0f;
                    }
                }
            });
        }
    }
};

float beta(float q) { return 1.0f / (q * q * std::sqrt(q)); } // Moffat profile, exponent 2.5

} // namespace

bool AstroEditor::splits(const EditParams& p) {
    return p.starAmount < 0.995f || p.starThin > 0.005f || std::fabs(p.starBrightness) > 0.01f || p.starHalo > 0.01f || p.starRound > 0.01f ||
           std::fabs(p.starSaturation - 1.0f) > 0.01f || p.starColour > 0.01f || p.defringe > 0.01f || p.starReduction > 0.01f || p.layer > 0.5f ||
           p.nebulaHazeBoost > 0.01f || std::fabs(p.structure) > 0.01f || p.darkLanes > 0.01f || p.coreRecover > 0.01f || p.redNebula > 0.01f ||
           std::fabs(p.fineDetail) > 0.01f || !p.heal.empty() || wantsNet(p);
}

int AstroEditor::visibleStars(const EditParams& p) const {
    const double n = static_cast<double>(mCatalog.stars().size());
    if (n < 1 || p.starAmount < 0.005f) return 0;
    return std::max(1, static_cast<int>(std::lround(std::pow(n, 1.0 - std::clamp<double>(p.starThin, 0.0, 1.0) * 0.85))));
}

// Splits the picture into sky and stars. Under each star the sky is rebuilt from what surrounds it, with
// matching grain. Stars only ever add light, so wherever the picture is darker than the rebuilt sky the
// picture itself is kept: dark dust between the stars survives.
// The network is good at telling what is a star, less so at what was behind a bright one. The brighter the star it
// took off, the less its idea of the sky there counts next to that of the surroundings. Within reach of a listed star
// that it agrees is one, it counts for little.
void AstroEditor::rebuildUnderStars(const Tile& a, Verdict& v) const {
    v.star.zeroed(a.count());
    const float inv = 1.0f / a.scale;
    ParallelPool::instance().parallelFor(0, (a.h + 31) / 32, [&](int b0, int b1) {
        const int ya = b0 * 32, yb = std::min(a.h, b1 * 32);
        mCatalog.visit(static_cast<float>(a.x0), a.y0 + static_cast<float>(ya) * a.scale, a.x0 + static_cast<float>(a.w) * a.scale, a.y0 + static_cast<float>(yb) * a.scale, 2.0f * a.scale, [&](int, const CatalogStar& s) {
            const float cx = (s.x + 0.5f - a.x0) * inv - 0.5f, cy = (s.y + 0.5f - a.y0) * inv - 0.5f, r = std::max(1.1f, s.reach * inv + 0.6f);
            const int mx = std::clamp(static_cast<int>(cx + 0.5f), 0, a.w - 1), my = std::clamp(static_cast<int>(cy + 0.5f), 0, a.h - 1);
            const size_t m = static_cast<size_t>(my) * a.w + mx;
            float light = 0.0f, taken = 0.0f;
            for (int c = 0; c < 3; ++c) { light += a.c[c][m] - v.clean[c][m]; taken += a.c[c][m] - v.bare[c][m]; }
            if (taken < 0.5f * light || light <= 0.0f) return; // the network sees no star here
            for (int y = std::max(ya, static_cast<int>(std::ceil(cy - r))); y <= std::min(yb - 1, static_cast<int>(cy + r)); ++y) {
                const float half = std::sqrt(std::max(0.0f, r * r - (y - cy) * (y - cy)));
                const int xa = std::max(0, static_cast<int>(std::ceil(cx - half))), xb = std::min(a.w - 1, static_cast<int>(std::floor(cx + half)));
                if (xa <= xb) std::memset(&v.star[static_cast<size_t>(y) * a.w + xa], 1, xb - xa + 1);
            }
        });
    }, 1);
    Pyramid pyr;
    pyr.allocate(a.w, a.h, 4);
    Pyramid::Level& fine = pyr.levels[0];
    forRows(a.h, [&](int y0, int y1) {
        for (size_t i = static_cast<size_t>(y0) * a.w; i < static_cast<size_t>(y1) * a.w; ++i) {
            float most = 0.0f, sky = 1e-6f;
            for (int c = 0; c < 3; ++c) {
                most = std::max(most, a.c[c][i] - v.bare[c][i]);
                sky = std::max(sky, v.clean[c][i]);
            }
            const float q = most / (0.1f * sky), trust = a.sky[i] < 0.98f ? 0.0f : (v.star[i] ? 0.3f : 1.0f) / (1.0f + q * q);
            for (int c = 0; c < 3; ++c) fine.v[i * 4 + c] = v.clean[c][i] * trust;
            fine.v[i * 4 + 3] = trust;
        }
    });
    pyr.pull(1);
    pyr.push(0);
    forRows(a.h, [&](int y0, int y1) {
        for (size_t i = static_cast<size_t>(y0) * a.w; i < static_cast<size_t>(y1) * a.w; ++i) {
            if (a.sky[i] >= 0.98f) for (int c = 0; c < 3; ++c) v.clean[c][i] = fine.v[i * 4 + c];
        }
    });
}

void AstroEditor::liftStars(const Tile& a, const EditParams& p, const Verdict& v, Tile& out) const {
    const bool ai = p.aiStars > 0.5f && !v.empty();
    out.place(a);
    std::memcpy(out.sky.data(), a.sky.data(), a.count() * sizeof(float));
    const int w = a.w, h = a.h;
    const float inv = 1.0f / a.scale;
    Buffer<uint8_t> mask; // 0 = sky, 1 = star, 2 = healed
    mask.zeroed(a.count());
    const float left = static_cast<float>(a.x0), right = left + static_cast<float>(w) * a.scale;
    const float edge = static_cast<float>(std::max(mWidth, mHeight));
    ParallelPool::instance().parallelFor(0, (h + 31) / 32, [&](int b0, int b1) {
        const int ya = b0 * 32, yb = std::min(h, b1 * 32);
        mCatalog.visit(left, a.y0 + static_cast<float>(ya) * a.scale, right, a.y0 + static_cast<float>(yb) * a.scale, 2.0f * a.scale, [&](int, const CatalogStar& s) {
            const float cx = (s.x + 0.5f - a.x0) * inv - 0.5f, cy = (s.y + 0.5f - a.y0) * inv - 0.5f, r = std::max(1.1f, s.reach * inv + 0.6f);
            for (int y = std::max(ya, static_cast<int>(std::ceil(cy - r))); y <= std::min(yb - 1, static_cast<int>(cy + r)); ++y) {
                const float half = std::sqrt(std::max(0.0f, r * r - (y - cy) * (y - cy)));
                const int xa = std::max(0, static_cast<int>(std::ceil(cx - half))), xb = std::min(w - 1, static_cast<int>(std::floor(cx + half)));
                if (xa <= xb) std::memset(&mask[static_cast<size_t>(y) * w + xa], 1, xb - xa + 1);
            }
        });
        markHealed(a, p, edge, ya, yb, [&](size_t i) { mask[i] = 2; });
    }, 1);

    // The land must not bleed into a star just above the horizon, nor the sky into a mark healed on the land
    bool landMarks = false;
    if (!p.heal.empty() && !mMask.empty()) for (size_t i = 0; i < a.count() && !landMarks; ++i) landMarks = mask[i] == 2 && a.sky[i] < 0.5f;
    auto fill = [&](Pyramid& pyr, bool land) {
        pyr.allocate(w, h, 4);
        forRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const size_t row = static_cast<size_t>(y) * w;
                float* d = &pyr.levels[0].v[row * 4];
                for (int x = 0; x < w; ++x, d += 4) {
                    const float side = land ? 1.0f - a.sky[row + x] : a.sky[row + x], k = mask[row + x] || side < 0.98f ? 0.0f : 1.0f;
                    d[0] = a.c[0][row + x] * k; d[1] = a.c[1][row + x] * k; d[2] = a.c[2][row + x] * k; d[3] = k;
                }
            }
        });
        pyr.pull(1);
        pyr.push(0);
    };
    Pyramid pyr, land;
    fill(pyr, false);
    if (landMarks) fill(land, true);
    // Grain: how much untouched pixels differ within 2 x 2 blocks, spread into the holes the same way
    Pyramid grain;
    grain.allocate((w + 1) / 2, (h + 1) / 2, 2);
    forRows(grain.levels[0].h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) for (int x = 0; x < grain.levels[0].w; ++x) {
            float* d = &grain.levels[0].v[(static_cast<size_t>(y) * grain.levels[0].w + x) * 2];
            d[0] = d[1] = 0.0f;
            if (y * 2 + 1 >= h || x * 2 + 1 >= w) continue;
            const size_t i = static_cast<size_t>(y * 2) * w + x * 2;
            if (mask[i] | mask[i + 1] | mask[i + w] | mask[i + w + 1]) continue;
            const float* g = a.c[1].data();
            const float mean = 0.25f * (g[i] + g[i + 1] + g[i + w] + g[i + w + 1]);
            const float e0 = g[i] - mean, e1 = g[i + 1] - mean, e2 = g[i + w] - mean, e3 = g[i + w + 1] - mean;
            d[0] = (e0 * e0 + e1 * e1 + e2 * e2 + e3 * e3) / 3.0f;
            d[1] = 1.0f;
        }
    });
    grain.pull(1);
    grain.push(0);

    const Pyramid::Level& near = pyr.levels[2]; // 4 x 4 averages of the sky between stars
    forRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t row = static_cast<size_t>(y) * w;
            const float* f = &pyr.levels[0].v[row * 4];
            const float* e = &grain.levels[0].v[static_cast<size_t>(y / 2) * grain.levels[0].w * 2];
            const float ny = std::clamp((y + 0.5f) * 0.25f - 0.5f, 0.0f, near.h - 1.0f);
            const int n0 = static_cast<int>(ny), n1 = std::min(n0 + 1, near.h - 1);
            const float* p0 = &near.v[static_cast<size_t>(n0) * near.w * 4];
            const float* p1 = &near.v[static_cast<size_t>(n1) * near.w * 4];
            const float ty = ny - n0;
            for (int x = 0; x < w; ++x, f += 4) {
                const uint8_t m = mask[row + x];
                const float sd = std::sqrt(std::max(0.0f, e[(x / 2) * 2])) * 1.1f;
                float under[3];
                if (ai && m != 2) {
                    // The network's stars, on the sky side of the horizon. Next to nothing means nothing: those
                    // pixels stay exactly as they were. Under a bright star comes the sky as rebuilt from around it,
                    // with fresh grain.
                    const uint32_t seed = hash2(a.x0 + x * a.scale, a.y0 + y * a.scale);
                    const float common = hashNormal(seed) * 0.8f;
                    float most = 0.0f;
                    for (int c = 0; c < 3; ++c) most = std::max(most, a.c[c][row + x] - v.bare[c][row + x]);
                    const float k = smoothstep(0.25f * sd, 0.75f * sd + 1e-9f, most) * a.sky[row + x], over = v.star[row + x] ? 1.0f : smoothstep(4.0f * sd, 15.0f * sd + 1e-9f, most);
                    for (int c = 0; c < 3; ++c) {
                        const float fresh = v.clean[c][row + x] + (common + 0.6f * hashNormal(hash2(static_cast<int>(seed), c + 1))) * sd;
                        const float sky = v.bare[c][row + x] + (fresh - v.bare[c][row + x]) * over;
                        out.c[c][row + x] = a.c[c][row + x] + (std::min(sky, a.c[c][row + x]) - a.c[c][row + x]) * k;
                    }
                    continue;
                }
                if (m) for (int c = 0; c < 3; ++c) under[c] = f[c];
                else {
                    // Stars too faint for the list still show as specks above their surroundings
                    const float nx = std::clamp((x + 0.5f) * 0.25f - 0.5f, 0.0f, near.w - 1.0f), tx = nx - static_cast<int>(nx);
                    const int c0 = static_cast<int>(nx) * 4, c1 = std::min(static_cast<int>(nx) + 1, near.w - 1) * 4;
                    float lift = 0.0f;
                    for (int c = 0; c < 3; ++c) {
                        under[c] = (p0[c0 + c] * (1 - tx) + p0[c1 + c] * tx) * (1 - ty) + (p1[c0 + c] * (1 - tx) + p1[c1 + c] * tx) * ty;
                        lift = std::max(lift, a.c[c][row + x] - under[c]);
                    }
                    // Gradually, so that fine texture in a nebula is not turned into dots
                    const float k = a.sky[row + x] < 0.98f ? 0.0f : smoothstep(2.0f * sd, 4.5f * sd + 1e-7f, lift);
                    for (int c = 0; c < 3; ++c) out.c[c][row + x] = a.c[c][row + x] + (std::min(a.c[c][row + x], under[c]) - a.c[c][row + x]) * k;
                    continue;
                }
                if (landMarks && m == 2 && a.sky[row + x] < 0.5f) for (int c = 0; c < 3; ++c) under[c] = land.levels[0].v[(row + x) * 4 + c];
                const uint32_t seed = hash2(a.x0 + x * a.scale, a.y0 + y * a.scale);
                const float common = hashNormal(seed) * 0.8f;
                for (int c = 0; c < 3; ++c) {
                    const float n = (common + 0.6f * hashNormal(hash2(static_cast<int>(seed), c + 1))) * sd;
                    // Where the picture is within the noise, only its brighter half can reach this line, and grain
                    // that replaces it must be bright too. Under a star's own light grain goes both ways.
                    const float over = smoothstep(1.0f * sd, 4.0f * sd + 1e-9f, a.c[c][row + x] - under[c]);
                    out.c[c][row + x] = m == 2 ? under[c] + n : std::min(a.c[c][row + x], under[c] + std::fabs(n) + (n - std::fabs(n)) * over);
                }
            }
        }
    });
}

// Puts the stars back into the starless picture, changed as asked. Works in linear light, where a star is
// simply added to the sky, with each pixel governed by the star that dominates it.
void AstroEditor::shapeStars(const Tile& a, const Tile& base, const Tile& clean, const EditParams& p, Tile& out) const {
    out.place(a);
    std::memcpy(out.sky.data(), a.sky.data(), a.count() * sizeof(float));
    const int w = a.w, h = a.h;
    const float inv = 1.0f / a.scale, size = std::clamp(p.starReduction, 0.0f, 1.0f), halo = std::clamp(p.starHalo, 0.0f, 1.0f);
    const float gain = std::exp2(p.starBrightness) * std::clamp(p.starAmount, 0.0f, 1.0f), round = std::clamp(p.starRound, 0.0f, 1.0f);
    const float colour = std::clamp(p.starColour, 0.0f, 1.0f), fringe = std::clamp(p.defringe, 0.0f, 1.0f), sat = std::clamp(p.starSaturation, 0.0f, 3.0f);
    const int keep = visibleStars(p);
    const bool shaped = size > 0.01f || halo > 0.01f || colour > 0.01f || fringe > 0.01f, thin = p.starThin > 0.005f;
    const float unlisted = 1.0f - smoothstep(0.0f, 0.12f, p.starThin); // specks fainter than any listed star go first
    const float narrow = size * 1.6f, typical = mCatalog.typicalHalf(), burn = mCatalog.burnLevel();
    const float black = std::max(mStats.skyLum, 1e-4f);
    ParallelPool::instance().parallelFor(0, (h + 31) / 32, [&](int b0, int b1) {
        const int ya = b0 * 32, yb = std::min(h, b1 * 32), rows = yb - ya;
        const size_t n = static_cast<size_t>(rows) * w;
        // Per pixel: summed profile, and profile-weighted visibility, level and colour of the stars there
        std::vector<float> sum(n, 0.0f), show(thin ? n : 0, 0.0f), level(shaped ? n : 0, 0.0f), tint[3], synth[3], blend(round > 0.01f ? n : 0, 0.0f);
        if (colour > 0.01f) for (auto& v : tint) v.assign(n, 0.0f);
        if (round > 0.01f) for (auto& v : synth) v.assign(n, 0.0f);
        const bool needed = thin || shaped || round > 0.01f;
        if (needed) mCatalog.visit(static_cast<float>(a.x0), a.y0 + static_cast<float>(ya) * a.scale, a.x0 + static_cast<float>(w) * a.scale, a.y0 + static_cast<float>(yb) * a.scale,
                                   2.0f * a.scale, [&](int index, const CatalogStar& s) {
            const float cx = (s.x + 0.5f - a.x0) * inv - 0.5f, cy = (s.y + 0.5f - a.y0) * inv - 0.5f, r = std::max(1.1f, s.reach * inv + 0.6f);
            const float width = std::max(s.half * inv, 0.55f), scale = 0.3195f / (width * width); // half height at `width`
            // Averaging pixels lowers a star's peak in reduced views
            const float shrink = std::min(1.0f, (s.half * s.half * 3.6f) / (s.half * s.half * 3.6f + (a.scale * a.scale - 1.0f)));
            const float peak = s.peak * shrink, x0 = std::log(static_cast<float>(index) + 1.0f) - std::log(static_cast<float>(keep) + 0.5f);
            const float seen = thin ? 1.0f - smoothstep(-0.25f, 0.25f, x0) : 1.0f;
            float dotAmp = 0.0f, dotScale = 0.0f;
            if (round > 0.01f) {
                // A round star with the same light, no wider than the narrow side of the original
                const float target = std::max(std::min(s.half, s.peak > 0.5f * burn ? s.half : typical) * inv, 0.55f);
                dotScale = 0.3195f / (target * target);
                dotAmp = peak * (s.peak > 0.5f * burn ? 1.0f : std::min(3.0f, (width * width) / (target * target)));
            }
            for (int y = std::max(ya, static_cast<int>(std::ceil(cy - r))); y <= std::min(yb - 1, static_cast<int>(cy + r)); ++y) {
                const float dy2 = (y - cy) * (y - cy), half = std::sqrt(std::max(0.0f, r * r - dy2));
                const int xa = std::max(0, static_cast<int>(std::ceil(cx - half))), xb = std::min(w - 1, static_cast<int>(std::floor(cx + half)));
                float* row = &sum[static_cast<size_t>(y - ya) * w];
                const size_t at = static_cast<size_t>(y - ya) * w;
                for (int x = xa; x <= xb; ++x) {
                    const float d2 = (x - cx) * (x - cx) + dy2, g = peak * beta(1.0f + d2 * scale) + 1e-7f;
                    row[x] += g;
                    if (thin) show[at + x] += g * seen;
                    if (shaped) level[at + x] += g * peak;
                    if (colour > 0.01f) for (int c = 0; c < 3; ++c) tint[c][at + x] += g * s.colour[c];
                    if (round > 0.01f) {
                        const float q = dotAmp * beta(1.0f + d2 * dotScale) * smoothstep(1.0f, 0.75f, std::sqrt(d2) / r);
                        for (int c = 0; c < 3; ++c) synth[c][at + x] += q * s.colour[c];
                        blend[at + x] = 1.0f;
                    }
                }
            }
        });
        std::vector<uint8_t> healed(p.heal.empty() ? 0 : n, 0);
        markHealed(a, p, static_cast<float>(std::max(mWidth, mHeight)), ya, yb, [&](size_t i) { healed[i - static_cast<size_t>(ya) * w] = 1; });
        for (int y = ya; y < yb; ++y) {
            const size_t row = static_cast<size_t>(y) * w, at = static_cast<size_t>(y - ya) * w;
            for (int x = 0; x < w; ++x) {
                const size_t i = row + x, j = at + x;
                if (!healed.empty() && healed[j]) { // what was painted over must not come back as a star
                    for (int c = 0; c < 3; ++c) out.c[c][i] = clean.c[c][i];
                    continue;
                }
                float s[3];
                for (int c = 0; c < 3; ++c) s[c] = std::max(0.0f, a.c[c][i] - base.c[c][i]);
                if (!needed || sum[j] <= 0.0f) {
                    if (s[0] + s[1] + s[2] > 0.0f) {
                        const float l = kR * s[0] + kG * s[1] + kB * s[2];
                        for (float& v : s) v = std::max(0.0f, l + (v - l) * sat) * gain * unlisted;
                    }
                    for (int c = 0; c < 3; ++c) out.c[c][i] = clean.c[c][i] + s[c];
                    continue;
                }
                const float under = 1.0f / sum[j];
                if (round > 0.01f && blend[j] > 0.0f) for (int c = 0; c < 3; ++c) s[c] += (synth[c][j] - s[c]) * round;
                float l = kR * s[0] + kG * s[1] + kB * s[2], k = gain;
                if (thin) k *= show[j] * under;
                if (shaped && l > 1e-8f) {
                    const float top = std::max(level[j] * under, 1e-7f), rel = std::min(l / top, 1.0f);
                    if (size > 0.01f) {
                        // Bright stars are narrowed more: their skirts are what fills the frame
                        const float strong = narrow * (0.35f + 0.22f * std::log1p(top / black));
                        k *= std::pow(rel, strong) * (1.0f - 0.25f * size);
                    }
                    if (halo > 0.01f) k *= 1.0f - halo * (1.0f - smoothstep(0.0f, 0.12f, rel)) * smoothstep(3.0f, 12.0f, top / black);
                    if (colour > 0.01f) {
                        const float mix = colour * smoothstep(0.35f * burn, 0.8f * burn, l);
                        for (int c = 0; c < 3; ++c) s[c] += (l * tint[c][j] * under - s[c]) * mix;
                    }
                    if (fringe > 0.01f) {
                        const float purple = std::max(0.0f, std::min(s[0], s[2]) - s[1]) * fringe, blue = std::max(0.0f, s[2] - 1.35f * std::max(s[0], s[1])) * fringe;
                        s[0] -= purple;
                        s[2] -= std::max(purple, blue);
                    }
                    l = kR * s[0] + kG * s[1] + kB * s[2];
                }
                for (int c = 0; c < 3; ++c) out.c[c][i] = clean.c[c][i] + std::max(0.0f, l + (s[c] - l) * sat) * k;
            }
        }
    }, 1);
}

// What the stars add on screen, so the sky underneath can be worked on without touching them.
void AstroEditor::starScreen(Tile& stars, const Tile& sky) {
    forRows(stars.h, [&](int y0, int y1) {
        for (int c = 0; c < 3; ++c) {
            float* __restrict d = stars.c[c].data();
            const float* __restrict s = sky.c[c].data();
            for (size_t i = static_cast<size_t>(y0) * stars.w; i < static_cast<size_t>(y1) * stars.w; ++i) {
                d[i] = std::min(std::max((d[i] - s[i]) / std::max(1.0f - s[i], 1e-3f), 0.0f), 1.0f);
            }
        }
    });
}

void AstroEditor::combine(Tile& sky, const Tile& stars, const EditParams& p) const {
    if (p.layer > 0.5f && p.layer < 1.5f) return;
    const float under = p.layer > 1.5f ? 0.0f : 1.0f;
    forRows(sky.h, [&](int y0, int y1) {
        for (int c = 0; c < 3; ++c) {
            float* __restrict d = sky.c[c].data();
            const float* __restrict s = stars.c[c].data();
            for (size_t i = static_cast<size_t>(y0) * sky.w; i < static_cast<size_t>(y1) * sky.w; ++i) {
                const float v = d[i] * under;
                d[i] = v + s[i] * (1.0f - v);
            }
        }
    });
}

// The look of a diffusion filter (glow) and of a telescope's spider (spikes) around the brightest stars.
void AstroEditor::addStarLight(Tile& t, const EditParams& p) const {
    if ((p.starGlow <= 0.01f && p.starSpikes <= 0.01f) || !mCatalogDone || mCatalog.stars().empty() || (p.layer > 0.5f && p.layer < 1.5f)) return;
    const auto& stars = mCatalog.stars();
    const int shown = visibleStars(p);
    const int glows = p.starGlow > 0.01f ? std::min<int>({static_cast<int>(stars.size()), shown, 40 + static_cast<int>(160 * p.starGlow)}) : 0;
    const int spikes = p.starSpikes > 0.01f ? std::min<int>({static_cast<int>(stars.size()), shown, 8 + static_cast<int>(70 * p.starSpikes)}) : 0;
    const float edge = static_cast<float>(std::max(mWidth, mHeight)), ref = std::max(stars[std::min<size_t>(4, stars.size() - 1)].flux, 1e-6f), inv = 1.0f / t.scale;
    const float angle = p.spikeAngle * 3.14159265f / 180.0f, ca = std::cos(angle), sa = std::sin(angle), amount = std::clamp(p.starAmount, 0.0f, 1.0f);
    forRows(t.h, [&](int y0, int y1) {
        auto add = [&](size_t i, float k, const float* colour, float sky) {
            for (int c = 0; c < 3; ++c) {
                const float s = std::min(k * (0.4f + 0.6f * std::min(colour[c], 2.0f)) * sky, 1.0f);
                t.c[c][i] += s * (1.0f - t.c[c][i]);
            }
        };
        for (int n = 0; n < std::max(glows, spikes); ++n) {
            const CatalogStar& s = stars[n];
            const float strength = std::min(1.3f, std::pow(s.flux / ref, 0.45f)) * amount;
            const float cx = (s.x + 0.5f - t.x0) * inv - 0.5f, cy = (s.y + 0.5f - t.y0) * inv - 0.5f;
            if (n < glows) {
                const float sigma = edge * (0.0012f + 0.0028f * strength) * inv, r = sigma * 3.2f, k2 = -0.5f / (sigma * sigma), k = 0.55f * p.starGlow * strength;
                for (int y = std::max<int>(y0, static_cast<int>(cy - r)); y < std::min<float>(static_cast<float>(y1), cy + r); ++y) {
                    for (int x = std::max(0, static_cast<int>(cx - r)); x < std::min<float>(static_cast<float>(t.w), cx + r); ++x) {
                        const size_t i = static_cast<size_t>(y) * t.w + x;
                        const float d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
                        add(i, k * (std::exp(k2 * d2) + 0.25f * std::exp(k2 * d2 * 6.0f)), s.colour, t.sky[i]);
                    }
                }
            }
            if (n < spikes) {
                const float len = edge * (0.004f + 0.05f * p.spikeLength) * strength * inv, wide = std::max(0.6f, 0.75f * mCatalog.typicalHalf() * inv), k = 0.9f * std::min(1.0f, 0.4f + p.starSpikes) * std::min(1.0f, strength * 1.2f);
                if (len < 1.5f) continue;
                for (int y = std::max<int>(y0, static_cast<int>(cy - len)); y < std::min<float>(static_cast<float>(y1), cy + len); ++y) {
                    for (int x = std::max(0, static_cast<int>(cx - len)); x < std::min<float>(static_cast<float>(t.w), cx + len); ++x) {
                        const float dx = x - cx, dy = y - cy, u = dx * ca + dy * sa, v = dy * ca - dx * sa;
                        const float across = std::min(std::fabs(u), std::fabs(v)), along = std::max(std::fabs(u), std::fabs(v)) / len;
                        if (across > 3.0f * wide || along >= 1.0f) continue;
                        const size_t i = static_cast<size_t>(y) * t.w + x;
                        const float fade = (1.0f - along) * (1.0f - along), thin = wide * (0.5f + 0.5f * (1.0f - along));
                        add(i, k * fade * std::exp(-0.5f * across * across / (thin * thin)), s.colour, t.sky[i]);
                    }
                }
            }
        }
    });
}

} // namespace darksky
