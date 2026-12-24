#include "astro_editor.h"
#include "edit_ops.h"

namespace darksky {

using namespace ops;

namespace {

// Smooth curve through five evenly spaced points that never overshoots them (Fritsch-Carlson).
struct ToneCurve {
    static constexpr int kSize = 1024;
    std::array<float, kSize + 2> t;
    bool active = false;

    explicit ToneCurve(const float (&offset)[5]) {
        float y[5], d[4], m[5];
        for (int i = 0; i < 5; ++i) {
            y[i] = std::clamp(i * 0.25f + offset[i], 0.0f, 1.0f);
            active = active || std::fabs(offset[i]) > 0.002f;
        }
        for (int i = 0; i < 4; ++i) d[i] = (y[i + 1] - y[i]) * 4.0f;
        m[0] = d[0];
        m[4] = d[3];
        for (int i = 1; i < 4; ++i) m[i] = d[i - 1] * d[i] <= 0.0f ? 0.0f : 0.5f * (d[i - 1] + d[i]);
        for (int i = 0; i < 4; ++i) {
            if (std::fabs(d[i]) < 1e-6f) { m[i] = m[i + 1] = 0.0f; continue; }
            const float a = m[i] / d[i], b = m[i + 1] / d[i], s = a * a + b * b;
            if (s > 9.0f) { m[i] = 3.0f / std::sqrt(s) * a * d[i]; m[i + 1] = 3.0f / std::sqrt(s) * b * d[i]; }
        }
        for (int k = 0; k <= kSize + 1; ++k) {
            const float x = std::min(static_cast<float>(k) / kSize, 1.0f);
            const int i = std::min(3, static_cast<int>(x * 4.0f));
            const float u = x * 4.0f - i, u2 = u * u, u3 = u2 * u;
            t[k] = std::clamp((2 * u3 - 3 * u2 + 1) * y[i] + (u3 - 2 * u2 + u) * 0.25f * m[i] + (-2 * u3 + 3 * u2) * y[i + 1] + (u3 - u2) * 0.25f * m[i + 1], 0.0f, 1.0f);
        }
    }
    float operator()(float x) const {
        const float p = x * kSize;
        const int i = static_cast<int>(p);
        return t[i] + (t[i + 1] - t[i]) * (p - i);
    }
};

// New luminance divided by old, tabulated against the square root of the old.
struct LumaLut {
    static constexpr int kSize = 1024;
    std::array<float, kSize + 2> t;
    LumaLut(float contrast, float shadows, float highlights) {
        const float cf = 1.0f + contrast, pivot = 0.18f; // an astro image has almost nothing at 50 % grey
        for (int i = 0; i <= kSize + 1; ++i) {
            const float s = static_cast<float>(std::max(i, 1)) / kSize, l0 = s * s;
            float l = cf >= 1.0f ? l0 * (1.0f + (cf - 1.0f) * (l0 - pivot) / (l0 + pivot)) : pivot + (l0 - pivot) * cf;
            l = std::max(l, 0.0f);
            l *= std::exp2(shadows * 1.4f * std::exp(-l / 0.05f));
            l *= std::exp2(highlights * 0.9f * smoothstep(0.06f, 0.6f, l));
            t[i] = std::min(l, 1.0f) / l0;
        }
    }
    float operator()(float l) const {
        const float p = std::sqrt(l) * kSize;
        const int i = static_cast<int>(p);
        return t[i] + (t[i + 1] - t[i]) * (p - i);
    }
};

void hueColour(float degrees, float (&out)[3]) { // fully saturated hue, scaled to luminance 1
    const float h = std::fmod(std::fmod(degrees, 360.0f) + 360.0f, 360.0f) / 60.0f, x = 1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f);
    const int i = static_cast<int>(h) % 6;
    const float r[6] = {1, x, 0, 0, x, 1}, g[6] = {x, 1, 1, x, 0, 0}, b[6] = {0, 0, x, 1, 1, x};
    // Part way to white, or a blue would have to be five times as strong as a green
    const float c[3] = {0.35f + 0.65f * r[i], 0.35f + 0.65f * g[i], 0.35f + 0.65f * b[i]};
    const float l = kR * c[0] + kG * c[1] + kB * c[2];
    for (int k = 0; k < 3; ++k) out[k] = c[k] / l;
}

} // namespace

// Contrast, colour, curves, vignette, sRGB encoding
void AstroEditor::finish(Tile& t, const EditParams& p) const {
    const SrgbLut& encode = srgbLut();
    const LumaLut skyLuma(p.contrast, p.shadows, p.highlights), groundLuma(std::clamp(p.contrast + p.groundContrast, -0.8f, 1.5f), p.shadows, p.highlights);
    const float sat = std::clamp(p.saturation, 0.0f, 3.0f), groundSat = std::clamp(p.groundSaturation, 0.0f, 3.0f);

    const ToneCurve all({p.curve0, p.curve1, p.curve2, p.curve3, p.curve4});
    const ToneCurve single[3] = {ToneCurve({p.redCurve0, p.redCurve1, p.redCurve2, p.redCurve3, p.redCurve4}),
                                 ToneCurve({p.greenCurve0, p.greenCurve1, p.greenCurve2, p.greenCurve3, p.greenCurve4}),
                                 ToneCurve({p.blueCurve0, p.blueCurve1, p.blueCurve2, p.blueCurve3, p.blueCurve4})};
    const bool curves = all.active || single[0].active || single[1].active || single[2].active;

    const float hues[7] = {p.hueRed, p.hueYellow, p.hueGreen, p.hueCyan, p.hueBlue, p.hueMagenta, p.hueRed};
    const float sats[7] = {p.satRed, p.satYellow, p.satGreen, p.satCyan, p.satBlue, p.satMagenta, p.satRed};
    const float lums[7] = {p.lumRed, p.lumYellow, p.lumGreen, p.lumCyan, p.lumBlue, p.lumMagenta, p.lumRed};
    bool mixer = false;
    for (int i = 0; i < 6; ++i) mixer = mixer || std::fabs(hues[i]) > 0.005f || std::fabs(sats[i]) > 0.005f || std::fabs(lums[i]) > 0.005f;
    const bool vibrance = std::fabs(p.vibrance) > 0.005f, tinted = p.shadowTint > 0.005f || p.lightTint > 0.005f;
    float dark[3], light[3];
    hueColour(p.shadowHue, dark);
    hueColour(p.lightHue, light);

    const bool corners = std::fabs(p.vignette) > 0.005f;
    const Geometry g = Geometry::of(p, mWidth, mHeight);
    double cx = 0, cy = 0;
    g.toSource((g.outW - 1) * 0.5, (g.outH - 1) * 0.5, cx, cy);
    const float invRadius = 4.0f / (static_cast<float>(g.outW) * g.outW + static_cast<float>(g.outH) * g.outH);
    const bool perPixel = mixer || vibrance || tinted || corners;

    forRows(t.h, [&](int y0, int y1) {
        constexpr int kN = 64;
        float root[3][kN];
        for (int y = y0; y < y1; ++y) for (int x0 = 0; x0 < t.w; x0 += kN) {
            const size_t i = static_cast<size_t>(y) * t.w + x0;
            const int n = std::min(kN, t.w - x0);
            float* __restrict R = &t.c[0][i];
            float* __restrict G = &t.c[1][i];
            float* __restrict B = &t.c[2][i];
            const float* __restrict m = &t.sky[i];
            if (perPixel) {
                const float dy = static_cast<float>(t.y0 + (y + 0.5f) * t.scale - cy);
                for (int k = 0; k < n; ++k) {
                    float r = R[k], gr = G[k], b = B[k];
                    const float l = kR * r + kG * gr + kB * b;
                    if (mixer || vibrance) {
                        const float hi = std::max({r, gr, b}), lo = std::min({r, gr, b}), c = hi - lo;
                        if (c > 1e-5f) {
                            float scale = 1.0f, bright = 0.0f;
                            const float pure = c / hi;
                            if (vibrance) scale += p.vibrance * (1.0f - pure) * 1.5f;
                            float turn = 0.0f;
                            if (mixer) {
                                float h = hi == r ? (gr - b) / c : hi == gr ? 2.0f + (b - r) / c : 4.0f + (r - gr) / c;
                                if (h < 0) h += 6.0f;
                                const int band = std::min(5, static_cast<int>(h));
                                const float f = smoothstep(0.0f, 1.0f, h - band), w = std::min(1.0f, pure * 4.0f); // greys have no hue to speak of
                                auto mix = [&](const float* v) { return (v[band] + (v[band + 1] - v[band]) * f) * w; };
                                turn = mix(hues) * 0.75f;
                                scale *= std::max(0.0f, 1.0f + mix(sats));
                                bright = mix(lums);
                                if (std::fabs(turn) > 1e-3f) {
                                    float nh = h + turn;
                                    nh -= 6.0f * std::floor(nh / 6.0f);
                                    const int s = std::min(5, static_cast<int>(nh));
                                    const float u = nh - s, up = lo + c * u, down = hi - c * u;
                                    switch (s) {
                                        case 0: r = hi; gr = up; b = lo; break;
                                        case 1: r = down; gr = hi; b = lo; break;
                                        case 2: r = lo; gr = hi; b = up; break;
                                        case 3: r = lo; gr = down; b = hi; break;
                                        case 4: r = up; gr = lo; b = hi; break;
                                        default: r = hi; gr = lo; b = down; break;
                                    }
                                    const float nl = kR * r + kG * gr + kB * b, fix = l / std::max(nl, 1e-6f);
                                    r *= fix; gr *= fix; b *= fix;
                                }
                            }
                            const float gain = std::exp2(bright);
                            r = (l + (r - l) * scale) * gain;
                            gr = (l + (gr - l) * scale) * gain;
                            b = (l + (b - l) * scale) * gain;
                        }
                    }
                    if (tinted) {
                        const float hi = smoothstep(0.02f, 0.30f, l), a = 0.6f * p.shadowTint * (1.0f - hi) * l, c = 0.6f * p.lightTint * hi * l;
                        r += a * (dark[0] - 1.0f) + c * (light[0] - 1.0f);
                        gr += a * (dark[1] - 1.0f) + c * (light[1] - 1.0f);
                        b += a * (dark[2] - 1.0f) + c * (light[2] - 1.0f);
                    }
                    if (corners) {
                        const float dx = static_cast<float>(t.x0 + (x0 + k + 0.5f) * t.scale - cx);
                        const float q = 1.0f + p.vignette * 0.92f * smoothstep(0.08f, 1.15f, (dx * dx + dy * dy) * invRadius);
                        r *= q; gr *= q; b *= q;
                    }
                    R[k] = std::min(std::max(r, 0.0f), 1.0f);
                    G[k] = std::min(std::max(gr, 0.0f), 1.0f);
                    B[k] = std::min(std::max(b, 0.0f), 1.0f);
                }
            }
            for (int k = 0; k < n; ++k) {
                const float l0 = std::min(kR * R[k] + kG * G[k] + kB * B[k], 1.0f);
                const float a = groundLuma(l0), f = a + (skyLuma(l0) - a) * m[k], l1 = l0 * f;
                const float s = sat * (groundSat + (1.0f - groundSat) * m[k]);
                root[0][k] = std::sqrt(std::min(std::max(l1 + (R[k] * f - l1) * s, 0.0f), 1.0f));
                root[1][k] = std::sqrt(std::min(std::max(l1 + (G[k] * f - l1) * s, 0.0f), 1.0f));
                root[2][k] = std::sqrt(std::min(std::max(l1 + (B[k] * f - l1) * s, 0.0f), 1.0f));
            }
            for (int c = 0; c < 3; ++c) {
                float* d = &t.c[c][i];
                if (curves) for (int k = 0; k < n; ++k) d[k] = all(single[c](std::min(encode(root[c][k]), 1.0f)));
                else for (int k = 0; k < n; ++k) d[k] = encode(root[c][k]);
            }
        }
    });
}

} // namespace darksky
