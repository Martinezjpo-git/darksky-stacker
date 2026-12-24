#include "sky_net.h"
#include "parallel_pool.h"
#include "simd.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace darksky {

namespace {

float half(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000) << 16, e = (h >> 10) & 31, m = h & 1023;
    if (e == 0) { // zero and the very small
        const float v = static_cast<float>(m) * (1.0f / 16777216.0f);
        return sign ? -v : v;
    }
    const uint32_t bits = sign | ((e + 112) << 23) | (m << 13);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}

struct Shape { int k, in, out; };
constexpr int kA = 32, kB = 48, kC = 64, kD = 96;
constexpr Shape kShapes[] = {
    {2, 3, kA}, {3, kA, kA}, {3, kA, kA},
    {2, kA, kB}, {3, kB, kB}, {3, kB, kB},
    {2, kB, kC}, {3, kC, kC}, {3, kC, kC},
    {2, kC, kD}, {3, kD, kD}, {3, kD, kD}, {3, kD, kD},
    {1, kD, kC}, {3, kC, kC}, {3, kC, kC},
    {1, kC, kB}, {3, kB, kB}, {3, kB, kB},
    {1, kB, kA}, {3, kA, kA}, {3, kA, kA},
    {3, kA, 24}};
constexpr int kLayers = static_cast<int>(sizeof(kShapes) / sizeof(kShapes[0]));

// What a window contributes at most, and what it only looks at. One window needs about 200 MB.
constexpr int kCore = 1152, kMargin = 96;

template <typename Fn> void forRows(int n, Fn&& fn) { ParallelPool::instance().parallelFor(0, n, std::forward<Fn>(fn), 8); }

} // namespace

std::shared_ptr<const SkyNet> SkyNet::parse(const uint8_t* data, size_t size) {
    size_t at = 8;
    uint32_t count = 0;
    if (!data || size < at || std::memcmp(data, "DSN1", 4) != 0) return nullptr;
    std::memcpy(&count, data + 4, 4);
    if (count != kLayers) return nullptr;
    auto net = std::make_shared<SkyNet>();
    for (const Shape& s : kShapes) {
        uint32_t head[3];
        if (size - at < sizeof head) return nullptr;
        std::memcpy(head, data + at, sizeof head);
        at += sizeof head;
        if (head[0] != static_cast<uint32_t>(s.k) || head[1] != static_cast<uint32_t>(s.in) || head[2] != static_cast<uint32_t>(s.out)) return nullptr;
        const size_t patch = static_cast<size_t>(s.k) * s.k * s.in, values = (patch + 1) * s.out;
        if (size - at < values * 2) return nullptr;
        bool sound = true;
        auto value = [&](size_t i) {
            uint16_t h;
            std::memcpy(&h, data + at + i * 2, 2);
            sound = sound && (h & 0x7C00) != 0x7C00; // no infinities
            return half(h);
        };
        Conv f;
        f.k = s.k; f.in = s.in; f.out = s.out;
        f.w.resize(patch * s.out);
        f.bias.resize(s.out);
        // From (out, in, y, x) to blocks of eight outputs, each in the order a patch lies in memory
        for (int o = 0; o < s.out; ++o) for (int i = 0; i < s.in; ++i) for (int y = 0; y < s.k; ++y) for (int x = 0; x < s.k; ++x) {
            const size_t from = ((static_cast<size_t>(o) * s.in + i) * s.k + y) * s.k + x;
            const size_t to = static_cast<size_t>(o / 8) * 8 * patch + ((static_cast<size_t>(y) * s.k + x) * s.in + i) * 8 + o % 8;
            f.w[to] = value(from);
        }
        for (int o = 0; o < s.out; ++o) f.bias[o] = value(patch * s.out + o);
        if (!sound) return nullptr;
        at += values * 2;
        net->mConvs.push_back(std::move(f));
    }
    return at == size ? net : nullptr;
}

void SkyNet::Map::shape(int width, int height, int channels) {
    w = width;
    h = height;
    c = channels;
    v.resize(static_cast<size_t>(w + 2) * (h + 2) * c);
    const size_t line = static_cast<size_t>(w + 2) * c;
    std::fill(v.begin(), v.begin() + static_cast<ptrdiff_t>(line), 0.0f);
    std::fill(v.end() - static_cast<ptrdiff_t>(line), v.end(), 0.0f);
    for (int y = 0; y < h; ++y) {
        std::fill_n(at(-1, y), c, 0.0f);
        std::fill_n(at(w, y), c, 0.0f);
    }
}

// Eight outputs for four neighbouring pixels at a time: eight running sums, which fit the registers of every
// processor this runs on.
void SkyNet::apply(const Conv& f, const Map& in, Map& out, int stride, bool relu) {
    out.shape(in.w / stride, in.h / stride, f.out);
    const int reach = f.k == 3 ? 1 : 0, run = f.k * f.in, step = stride * f.in;
    const size_t line = static_cast<size_t>(in.w + 2) * in.c, patch = static_cast<size_t>(f.k) * run;
    const v4f zero = splat(0.0f);
    forRows(out.h, [&](int y0, int y1) { for (int y = y0; y < y1; ++y) for (int o = 0; o < f.out; o += 8) {
        const float* w = &f.w[static_cast<size_t>(o) * patch];
        const v4f b0 = load4(&f.bias[o]), b1 = load4(&f.bias[o + 4]);
        int x = 0;
        for (; x + 4 <= out.w; x += 4) {
            const float* p = in.at(x * stride - reach, y * stride - reach);
            v4f s00 = b0, s01 = b1, s10 = b0, s11 = b1, s20 = b0, s21 = b1, s30 = b0, s31 = b1;
            const float* q = w;
            for (int r = 0; r < f.k; ++r, p += line) for (int i = 0; i < run; ++i, q += 8) {
                const v4f w0 = load4(q), w1 = load4(q + 4);
                const v4f a = splat(p[i]), b = splat(p[i + step]), c = splat(p[i + 2 * step]), d = splat(p[i + 3 * step]);
                s00 += w0 * a; s01 += w1 * a;
                s10 += w0 * b; s11 += w1 * b;
                s20 += w0 * c; s21 += w1 * c;
                s30 += w0 * d; s31 += w1 * d;
            }
            float* t = out.at(x, y) + o;
            const int n = f.out;
            auto put = [&](float* to, v4f v) { store4(to, relu ? (v > zero ? v : zero) : v); };
            put(t, s00); put(t + 4, s01);
            put(t + n, s10); put(t + n + 4, s11);
            put(t + 2 * n, s20); put(t + 2 * n + 4, s21);
            put(t + 3 * n, s30); put(t + 3 * n + 4, s31);
        }
        for (; x < out.w; ++x) {
            const float* p = in.at(x * stride - reach, y * stride - reach);
            v4f s0 = b0, s1 = b1;
            const float* q = w;
            for (int r = 0; r < f.k; ++r, p += line) for (int i = 0; i < run; ++i, q += 8) {
                const v4f a = splat(p[i]);
                s0 += load4(q) * a;
                s1 += load4(q + 4) * a;
            }
            float* t = out.at(x, y) + o;
            store4(t, relu ? (s0 > zero ? s0 : zero) : s0);
            store4(t + 4, relu ? (s1 > zero ? s1 : zero) : s1);
        }
    } });
}

// The same U-Net as build() in ml/train.py
void SkyNet::window(const Map& picture, Map& result) const {
    Map skip[3], a, b;
    int l = 0;
    const Map* from = &picture;
    auto more = [&](Map& m) { // a layer that adds to what is there
        apply(mConvs[l++], m, b, 1, true);
        const size_t line = static_cast<size_t>(m.w) * m.c;
        forRows(m.h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* __restrict d = m.at(0, y);
                const float* __restrict q = b.at(0, y);
                for (size_t i = 0; i < line; ++i) d[i] += q[i];
            }
        });
    };
    for (int level = 0; level < 4; ++level) {
        apply(mConvs[l++], *from, a, 2, true);
        more(a);
        more(a);
        if (level < 3) {
            std::swap(skip[level], a);
            from = &skip[level];
        }
    }
    more(a);
    for (int level = 2; level >= 0; --level) {
        apply(mConvs[l++], a, b, 1, false);
        Map& s = skip[level]; // the coarser map, doubled in size, is added to what was kept on the way down
        forRows(s.h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) for (int x = 0; x < s.w; ++x) {
                const float* __restrict q = b.at(x / 2, y / 2);
                float* __restrict d = s.at(x, y);
                for (int c = 0; c < s.c; ++c) d[c] += q[c];
            }
        });
        std::swap(a, s);
        more(a);
        more(a);
    }
    apply(mConvs[l], a, result, 1, false);
}

void SkyNet::run(const float* const in[3], int w, int h, float* const stars[3], float* const noise[3]) const {
    const int cols = (w + kCore - 1) / kCore, rows = (h + kCore - 1) / kCore;
    Map picture, result;
    for (int k = 0; k < cols * rows; ++k) {
        const int cx = static_cast<int>(static_cast<int64_t>(w) * (k % cols) / cols), ex = static_cast<int>(static_cast<int64_t>(w) * (k % cols + 1) / cols);
        const int cy = static_cast<int>(static_cast<int64_t>(h) * (k / cols) / rows), ey = static_cast<int>(static_cast<int64_t>(h) * (k / cols + 1) / rows);
        const int x0 = std::max(0, cx - kMargin), y0 = std::max(0, cy - kMargin);
        // Sizes must halve four times; the rest is filled by repeating the edge
        const int ww = (std::min(w, ex + kMargin) - x0 + 15) & ~15, wh = (std::min(h, ey + kMargin) - y0 + 15) & ~15;
        picture.shape(ww, wh, 3);
        forRows(wh, [&](int ya, int yb) {
            for (int y = ya; y < yb; ++y) for (int x = 0; x < ww; ++x) {
                const size_t i = static_cast<size_t>(std::min(y0 + y, h - 1)) * w + std::min(x0 + x, w - 1);
                float* d = picture.at(x, y);
                for (int c = 0; c < 3; ++c) d[c] = in[c][i];
            }
        });
        window(picture, result);
        forRows(ey - cy, [&](int ya, int yb) {
            for (int y = cy + ya; y < cy + yb; ++y) for (int x = cx; x < ex; ++x) {
                const float* q = result.at((x - x0) / 2, (y - y0) / 2) + ((y - y0) % 2 * 2 + (x - x0) % 2) * 6;
                const size_t i = static_cast<size_t>(y) * w + x;
                for (int c = 0; c < 3; ++c) {
                    stars[c][i] = q[c];
                    noise[c][i] = q[c + 3];
                }
            }
        });
    }
}

} // namespace darksky
