#include "star_catalog.h"
#include "parallel_pool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

namespace darksky {

namespace {

constexpr float kR = 0.2126f, kG = 0.7152f, kB = 0.0722f;
constexpr int kReachCap = 96;
constexpr int kDirs = 16;

float quantile(std::vector<float>& v, float q) {
    const size_t i = static_cast<size_t>(q * (v.size() - 1));
    std::nth_element(v.begin(), v.begin() + i, v.end());
    return v[i];
}

// Sky level and noise on a coarse grid, read back with bilinear interpolation.
struct SkyGrid {
    int cell = 32, cols = 0, rows = 0;
    std::vector<float> level, noise, rgb[3];

    void smooth(std::vector<float>& g) const {
        std::vector<float> out(g.size());
        for (int y = 0; y < rows; ++y) for (int x = 0; x < cols; ++x) {
            float v[9];
            int n = 0;
            for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                const int a = x + dx, b = y + dy;
                if (a >= 0 && b >= 0 && a < cols && b < rows) v[n++] = g[static_cast<size_t>(b) * cols + a];
            }
            std::nth_element(v, v + n / 2, v + n);
            out[static_cast<size_t>(y) * cols + x] = v[n / 2];
        }
        g.swap(out);
    }
    float at(const std::vector<float>& g, float x, float y) const {
        const float fx = std::clamp(x / cell - 0.5f, 0.0f, cols - 1.0f), fy = std::clamp(y / cell - 0.5f, 0.0f, rows - 1.0f);
        const int c = static_cast<int>(fx), r = static_cast<int>(fy), c1 = std::min(c + 1, cols - 1), r1 = std::min(r + 1, rows - 1);
        const float tx = fx - c, ty = fy - r;
        const float a = g[static_cast<size_t>(r) * cols + c] * (1 - tx) + g[static_cast<size_t>(r) * cols + c1] * tx;
        const float b = g[static_cast<size_t>(r1) * cols + c] * (1 - tx) + g[static_cast<size_t>(r1) * cols + c1] * tx;
        return a * (1 - ty) + b * ty;
    }
};

// Luminance of rows [y0, y1), lightly smoothed (1 2 1 both ways) so single noisy pixels are not peaks.
void smoothRows(const float* rgb, int w, int h, int y0, int y1, std::vector<float>& out) {
    const int rows = y1 - y0;
    std::vector<float> lum(static_cast<size_t>(rows + 2) * w);
    for (int y = -1; y <= rows; ++y) {
        const float* __restrict s = rgb + static_cast<size_t>(std::clamp(y0 + y, 0, h - 1)) * w * 3;
        float* __restrict d = &lum[static_cast<size_t>(y + 1) * w];
        for (int x = 0; x < w; ++x) d[x] = kR * s[x * 3] + kG * s[x * 3 + 1] + kB * s[x * 3 + 2];
    }
    out.resize(static_cast<size_t>(rows) * w);
    std::vector<float> col(static_cast<size_t>(w) + 2);
    for (int y = 0; y < rows; ++y) {
        const float* __restrict a = &lum[static_cast<size_t>(y) * w];
        const float* __restrict b = a + w;
        const float* __restrict c = b + w;
        for (int x = 0; x < w; ++x) col[x + 1] = 0.25f * (a[x] + c[x]) + 0.5f * b[x];
        col[0] = col[1];
        col[w + 1] = col[w];
        float* __restrict d = &out[static_cast<size_t>(y) * w];
        for (int x = 0; x < w; ++x) d[x] = 0.25f * (col[x] + col[x + 2]) + 0.5f * col[x + 1];
    }
}

} // namespace

void StarCatalog::clear() {
    mStars.clear();
    mStart.clear();
    mOrder.clear();
    mTypicalHalf = 1.5f;
    mMaxReach = 0.0f;
}

void StarCatalog::build(const float* rgb, int w, int h, const MaskMap* sky) {
    clear();
    if (w < 32 || h < 32) return;
    auto& pool = ParallelPool::instance();
    auto lumAt = [&](int x, int y) {
        const float* s = rgb + (static_cast<size_t>(y) * w + x) * 3;
        return kR * s[0] + kG * s[1] + kB * s[2];
    };

    SkyGrid g;
    g.cell = std::clamp(std::max(w, h) / 128, 24, 64);
    g.cols = (w + g.cell - 1) / g.cell;
    g.rows = (h + g.cell - 1) / g.cell;
    for (auto* v : {&g.level, &g.noise, &g.rgb[0], &g.rgb[1], &g.rgb[2]}) v->resize(static_cast<size_t>(g.cols) * g.rows);
    std::mutex lock;
    float brightest = 0.0f;
    pool.parallelFor(0, g.rows, [&](int r0, int r1) {
        std::vector<float> s, v, ch[3];
        float top = 0.0f;
        for (int r = r0; r < r1; ++r) {
            const int ya = r * g.cell, yb = std::min(h, ya + g.cell);
            smoothRows(rgb, w, h, ya, yb, s);
            for (int c = 0; c < g.cols; ++c) {
                const int xa = c * g.cell, xb = std::min(w, xa + g.cell);
                v.clear();
                for (auto& k : ch) k.clear();
                for (int y = ya; y < yb; y += 2) for (int x = xa + (y / 2 & 1); x < xb; x += 2) {
                    v.push_back(s[static_cast<size_t>(y - ya) * w + x]);
                    top = std::max(top, v.back());
                    if (x & 2) continue;
                    const float* q = rgb + (static_cast<size_t>(y) * w + x) * 3;
                    for (int k = 0; k < 3; ++k) ch[k].push_back(q[k]);
                }
                const size_t i = static_cast<size_t>(r) * g.cols + c;
                if (v.size() < 4 || ch[0].empty()) continue;
                // Below the middle of the distribution there are few stars, even in the Milky Way
                const float mid = quantile(v, 0.42f), low = quantile(v, 0.12f);
                g.level[i] = mid;
                g.noise[i] = std::max((mid - low) / 0.97f, 1e-7f);
                for (int k = 0; k < 3; ++k) g.rgb[k][i] = quantile(ch[k], 0.45f);
            }
        }
        std::lock_guard<std::mutex> hold(lock);
        brightest = std::max(brightest, top);
    }, 1);
    // Where stars burn out in this stack: at most 1, less when frames were levelled or the picture is dim
    const float burn = std::clamp(brightest, 0.05f, 1.0f);
    for (auto* v : {&g.level, &g.noise, &g.rgb[0], &g.rgb[1], &g.rgb[2]}) g.smooth(*v);

    // Directions for the radial profile
    static const auto kUnit = [] {
        std::array<std::array<float, 2>, kDirs> u{};
        for (int i = 0; i < kDirs; ++i) {
            const float a = 6.2831853f * i / kDirs;
            u[i] = {std::cos(a), std::sin(a)};
        }
        return u;
    }();

    constexpr int kBand = 64;
    pool.parallelFor(0, (h + kBand - 1) / kBand, [&](int b0, int b1) {
        std::vector<float> s;
        std::vector<CatalogStar> found;
        for (int band = b0; band < b1; ++band) {
            const int ya = std::max(2, band * kBand), yb = std::min(h - 2, (band + 1) * kBand);
            if (ya >= yb) continue;
            smoothRows(rgb, w, h, ya - 2, yb + 2, s);
            for (int y = ya; y < yb; ++y) {
                const float* m = &s[static_cast<size_t>(y - ya + 2) * w];
                for (int x = 2; x < w - 2; ++x) {
                    const float v = m[x];
                    if (v < m[x - 1] || v <= m[x + 1] || v < m[x - w] || v <= m[x + w]) continue;
                    if (v < m[x - w - 1] || v < m[x - w + 1] || v <= m[x + w - 1] || v <= m[x + w + 1]) continue;
                    const float bg = g.at(g.level, x, y), sd = g.at(g.noise, x, y);
                    if (v < bg + 5.0f * sd) continue;
                    if (v < m[x - 2] || v < m[x + 2] || v < m[x - 2 * w] || v < m[x + 2 * w]) continue;
                    if (sky && !sky->empty() && sky->sample((x + 0.5f) / w, (y + 0.5f) / h) < 0.5f) continue;

                    CatalogStar star{};
                    auto shift = [](float a, float c, float b) {
                        const float d = a - 2 * c + b;
                        return d < -1e-9f ? std::clamp(0.5f * (a - b) / d, -0.5f, 0.5f) : 0.0f;
                    };
                    star.x = x + shift(m[x - 1], v, m[x + 1]);
                    star.y = y + shift(m[x - w], v, m[x + w]);
                    const float top = std::max(v, lumAt(x, y)) - bg;
                    float line[kDirs];
                    auto ring = [&](float r, float q) {
                        for (int k = 0; k < kDirs; ++k) {
                            const int sx = std::clamp(static_cast<int>(star.x + kUnit[k][0] * r + 0.5f), 0, w - 1);
                            const int sy = std::clamp(static_cast<int>(star.y + kUnit[k][1] * r + 0.5f), 0, h - 1);
                            line[k] = lumAt(sx, sy) - bg;
                        }
                        const int i = static_cast<int>(q * (kDirs - 1));
                        std::nth_element(line, line + i, line + kDirs);
                        return line[i];
                    };
                    // Half width in the narrow direction, above `floor`
                    auto halfWidth = [&](float floor) {
                        const float mid = floor + 0.5f * (top - floor);
                        float widths[kDirs / 2];
                        for (int k = 0; k < kDirs / 2; ++k) {
                            float before = top, width = 24.0f;
                            for (int r = 1; r <= 24; ++r) {
                                float mean = 0.0f;
                                for (int side = -1; side <= 1; side += 2) {
                                    const float fx = std::clamp(star.x + side * kUnit[k][0] * r, 0.0f, w - 1.001f), fy = std::clamp(star.y + side * kUnit[k][1] * r, 0.0f, h - 1.001f);
                                    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
                                    const float tx = fx - ix, ty = fy - iy;
                                    mean += 0.5f * ((lumAt(ix, iy) * (1 - tx) + lumAt(ix + 1, iy) * tx) * (1 - ty) + (lumAt(ix, iy + 1) * (1 - tx) + lumAt(ix + 1, iy + 1) * tx) * ty - bg);
                                }
                                if (mean < mid) {
                                    width = r - 1 + (before - mid) / std::max(before - mean, 1e-9f);
                                    break;
                                }
                                before = mean;
                            }
                            widths[k] = width;
                        }
                        std::sort(widths, widths + kDirs / 2);
                        return widths[1];
                    };
                    // The star sits on whatever glows right around it, which in a nebula is well above the sky
                    const bool clipped = v > 0.6f * burn;
                    float floor = ring(5.0f, 0.5f);
                    if (clipped) floor = std::min({floor, ring(10.0f, 0.5f), ring(16.0f, 0.5f), ring(24.0f, 0.5f)});
                    star.half = halfWidth(std::max(0.0f, floor));
                    if (star.half > (clipped ? 23.0f : 6.5f)) continue; // a cloud of gas or a hilltop light
                    const float around = std::max(0.0f, ring(std::max(3.0f, star.half * 3.0f + 1.0f), 0.5f)), peak = top - around;
                    // More light means more shot noise, so bumps on a bright star's skirt need more contrast
                    if (peak < 4.5f * sd * std::sqrt(std::max(1.0f, (around + bg) / std::max(bg, 1e-6f)))) continue;
                    if (peak < 0.12f * top) continue;

                    // Follow the star outwards until it is lost in the sky or in its neighbours, but no further
                    // than a star of this width and brightness can reach
                    const float faint = std::max(0.5f * sd, 0.0004f * peak);
                    const float limit = std::min<float>(kReachCap, 2.0f + star.half * std::sqrt((std::pow(peak / faint, 0.625f) - 1.0f) / 0.3195f));
                    float least = top, reach = 2.0f;
                    int stuck = 0;
                    star.flux = peak;
                    for (int r = 2; r <= limit; ++r) {
                        const float q = ring(static_cast<float>(r), 0.4f);
                        reach = static_cast<float>(r);
                        if (q < faint) break;
                        if (q > around) star.flux += (q - around) * 6.2831853f * r;
                        if (q < least * 0.985f) { least = q; stuck = 0; }
                        else if (++stuck > 3) { reach -= 3.0f; break; }
                    }
                    star.reach = std::min(std::max(reach + 1.0f + 0.25f * std::max(0.0f, reach - 10.0f), star.half * 2.6f), static_cast<float>(kReachCap));
                    star.peak = peak;

                    // Colour from pixels that are not burnt out
                    float sum[3] = {0, 0, 0}, total = 0.0f;
                    const int cr = static_cast<int>(std::ceil(std::min(star.reach, std::max(3.0f, star.half * 3.0f))));
                    float sky3[3];
                    for (int k = 0; k < 3; ++k) sky3[k] = g.at(g.rgb[k], x, y);
                    for (int dy = -cr; dy <= cr; ++dy) for (int dx = -cr; dx <= cr; ++dx) {
                        const int px = x + dx, py = y + dy;
                        if (px < 0 || py < 0 || px >= w || py >= h || dx * dx + dy * dy > cr * cr) continue;
                        const float* q = rgb + (static_cast<size_t>(py) * w + px) * 3;
                        if (std::max({q[0], q[1], q[2]}) > 0.8f * burn) continue;
                        const float l = kR * (q[0] - sky3[0]) + kG * (q[1] - sky3[1]) + kB * (q[2] - sky3[2]);
                        if (l < 0.1f * std::min(peak, 0.5f * burn)) continue;
                        for (int k = 0; k < 3; ++k) sum[k] += q[k] - sky3[k];
                        total += l;
                    }
                    for (int k = 0; k < 3; ++k) star.colour[k] = total > 1e-7f ? std::clamp(sum[k] / total, 0.15f, 5.0f) : 1.0f;
                    found.push_back(star);
                }
            }
        }
        std::lock_guard<std::mutex> hold(lock);
        mStars.insert(mStars.end(), found.begin(), found.end());
    }, 1);

    std::sort(mStars.begin(), mStars.end(), [](const CatalogStar& a, const CatalogStar& b) {
        if (a.flux != b.flux) return a.flux > b.flux;
        return a.y != b.y ? a.y < b.y : a.x < b.x;
    });

    // Knots of gas are wider than the stars of the same picture. Burnt-out stars may be wide too, within reason.
    std::vector<float> widths;
    for (const CatalogStar& s : mStars) if (s.peak < 0.5f * burn && widths.size() < 6000) widths.push_back(s.half);
    if (widths.size() > 10) mTypicalHalf = quantile(widths, 0.5f);
    const float faintest = std::max(2.0f * mTypicalHalf, mTypicalHalf + 1.0f), burnt = std::max(7.0f * mTypicalHalf, 9.0f);
    mBurn = burn;
    mStars.erase(std::remove_if(mStars.begin(), mStars.end(), [&](const CatalogStar& s) {
        return s.half > faintest + (burnt - faintest) * std::clamp((s.peak / burn - 0.3f) / 0.4f, 0.0f, 1.0f);
    }), mStars.end());

    // Bumps on the flat top of a burnt-out star are part of that star
    mCols = (w + kCell - 1) / kCell;
    mRows = (h + kCell - 1) / kCell;
    std::vector<std::vector<uint32_t>> cells(static_cast<size_t>(mCols) * mRows);
    std::vector<CatalogStar> kept;
    kept.reserve(mStars.size());
    for (const CatalogStar& s : mStars) {
        const int c = cell(s.x, mCols), r = cell(s.y, mRows);
        bool part = false;
        for (int y = std::max(0, r - 1); y <= std::min(mRows - 1, r + 1) && !part; ++y) for (int x = std::max(0, c - 1); x <= std::min(mCols - 1, c + 1) && !part; ++x) {
            for (uint32_t i : cells[static_cast<size_t>(y) * mCols + x]) {
                const CatalogStar& b = kept[i];
                const float dx = b.x - s.x, dy = b.y - s.y, near = std::max(1.5f, b.half * 1.3f);
                if (dx * dx + dy * dy < near * near) { part = true; break; }
            }
        }
        if (part) continue;
        cells[static_cast<size_t>(r) * mCols + c].push_back(static_cast<uint32_t>(kept.size()));
        kept.push_back(s);
        mMaxReach = std::max(mMaxReach, s.reach);
    }
    mStars.swap(kept);
    mStart.assign(cells.size() + 1, 0);
    mOrder.reserve(mStars.size());
    for (size_t i = 0; i < cells.size(); ++i) {
        mStart[i] = static_cast<uint32_t>(mOrder.size());
        mOrder.insert(mOrder.end(), cells[i].begin(), cells[i].end());
    }
    mStart[cells.size()] = static_cast<uint32_t>(mOrder.size());
}

void StarCatalog::neutralGains(float& red, float& blue) const {
    red = blue = 1.0f;
    std::vector<float> r, b;
    for (const CatalogStar& s : mStars) {
        if (r.size() >= 2000) break;
        if (s.colour[1] < 0.2f || s.peak > 0.8f * mBurn) continue;
        r.push_back(s.colour[0] / s.colour[1]);
        b.push_back(s.colour[2] / s.colour[1]);
    }
    if (r.size() < 20) return;
    red = std::clamp(1.0f / quantile(r, 0.5f), 0.4f, 2.5f);
    blue = std::clamp(1.0f / quantile(b, 0.5f), 0.4f, 2.5f);
}

} // namespace darksky
