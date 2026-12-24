#include "star_align.h"
#include "parallel_pool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <numeric>
#include <random>

namespace darksky {

// --- Mask sampling ---
float MaskMap::sample(float normX, float normY) const {
    if (v.empty()) return 255.0f;
    const float fx = std::clamp(normX * width - 0.5f, 0.0f, static_cast<float>(width - 1));
    const float fy = std::clamp(normY * height - 0.5f, 0.0f, static_cast<float>(height - 1));
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
    const float tx = fx - x0, ty = fy - y0;
    const float top = v[static_cast<size_t>(y0) * width + x0] * (1 - tx) + v[static_cast<size_t>(y0) * width + x1] * tx;
    const float bot = v[static_cast<size_t>(y1) * width + x0] * (1 - tx) + v[static_cast<size_t>(y1) * width + x1] * tx;
    return top * (1 - ty) + bot * ty;
}

void MaskMap::sampleRow(float normY, int outW, uint8_t* out) const {
    if (v.empty()) {
        std::memset(out, 255, outW);
        return;
    }
    const float fy = std::clamp(normY * height - 0.5f, 0.0f, static_cast<float>(height - 1));
    const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, height - 1);
    const float ty = fy - y0;
    const uint8_t* a = &v[static_cast<size_t>(y0) * width];
    const uint8_t* b = &v[static_cast<size_t>(y1) * width];
    const float step = static_cast<float>(width) / outW;
    for (int x = 0; x < outW; ++x) {
        const float fx = std::clamp((x + 0.5f) * step - 0.5f, 0.0f, static_cast<float>(width - 1));
        const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, width - 1);
        const float tx = fx - x0;
        const float top = a[x0] + (a[x1] - a[x0]) * tx, bot = b[x0] + (b[x1] - b[x0]) * tx;
        out[x] = static_cast<uint8_t>(top + (bot - top) * ty + 0.5f);
    }
}

// --- Homography helpers ---
Homography Homography::inverse() const {
    Homography inv;
    const double a = m[0], b = m[1], c = m[2], d = m[3], e = m[4], f = m[5], g = m[6], h = m[7], i = m[8];
    const double c00 = e * i - f * h, c01 = f * g - d * i, c02 = d * h - e * g;
    const double det = a * c00 + b * c01 + c * c02;
    if (std::abs(det) < 1e-12) return inv;
    const double s = 1.0 / det;
    inv.m[0] = c00 * s; inv.m[1] = (c * h - b * i) * s; inv.m[2] = (b * f - c * e) * s;
    inv.m[3] = c01 * s; inv.m[4] = (a * i - c * g) * s; inv.m[5] = (c * d - a * f) * s;
    inv.m[6] = c02 * s; inv.m[7] = (b * g - a * h) * s; inv.m[8] = (a * e - b * d) * s;
    inv.inliers = inliers;
    inv.rms = rms;
    inv.valid = valid;
    return inv;
}

void Homography::apply(double x, double y, double& ox, double& oy) const {
    const double w = m[6] * x + m[7] * y + m[8];
    if (std::abs(w) < 1e-12) {
        ox = x;
        oy = y;
        return;
    }
    ox = (m[0] * x + m[1] * y + m[2]) / w;
    oy = (m[3] * x + m[4] * y + m[5]) / w;
}

namespace {

float medianOf(std::vector<float>& vals) {
    if (vals.empty()) return 0.0f;
    const size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + mid, vals.end());
    return vals[mid];
}

struct CodeSource {
    const uint16_t* p;
    float value(size_t i) const { return (p[i] - kCodeZero) * kCodeToLinear; }
};
struct FloatSource {
    const float* p;
    float value(size_t i) const { return p[i]; }
};

constexpr float kLumR = 0.2126f, kLumG = 0.7152f, kLumB = 0.0722f;

// Box-binned RGB working copy. Averaging (rather than skipping pixels) keeps every star's light.
struct Binned {
    int w = 0, h = 0, box = 1;
    std::vector<float> lum, r, g, b;
};

template <typename Src>
Binned binFrame(const Src& src, int width, int height, int targetLongEdge) {
    Binned o;
    o.box = std::max(1, static_cast<int>(std::lround(std::max(width, height) / static_cast<double>(targetLongEdge))));
    o.w = width / o.box;
    o.h = height / o.box;
    const size_t n = static_cast<size_t>(o.w) * o.h;
    o.lum.resize(n); o.r.resize(n); o.g.resize(n); o.b.resize(n);
    const float norm = 1.0f / static_cast<float>(o.box * o.box);
    parallelForRows(o.h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t row = static_cast<size_t>(y) * o.w;
            float* R = &o.r[row];
            float* G = &o.g[row];
            float* B = &o.b[row];
            for (int sy = 0; sy < o.box; ++sy) {
                size_t i = (static_cast<size_t>(y) * o.box + sy) * width * 3;
                for (int x = 0; x < o.w; ++x) {
                    for (int sx = 0; sx < o.box; ++sx, i += 3) {
                        R[x] += src.value(i);
                        G[x] += src.value(i + 1);
                        B[x] += src.value(i + 2);
                    }
                }
            }
            for (int x = 0; x < o.w; ++x) {
                R[x] *= norm; G[x] *= norm; B[x] *= norm;
                o.lum[row + x] = kLumR * R[x] + kLumG * G[x] + kLumB * B[x];
            }
        }
    });
    return o;
}

// Local sky level and noise on a coarse tile grid, so light-pollution gradients and the Milky Way
// neither hide faint stars nor get mistaken for them.
struct SkyModel {
    int gw = 0, gh = 0;
    static constexpr int kTile = 32;
    std::vector<float> level, sigma;

    void sampleRow(const std::vector<float>& grid, int y, int w, float* out) const {
        const float fy = std::clamp((y + 0.5f) / kTile - 0.5f, 0.0f, static_cast<float>(gh - 1));
        const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, gh - 1);
        const float ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const float fx = std::clamp((x + 0.5f) / kTile - 0.5f, 0.0f, static_cast<float>(gw - 1));
            const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, gw - 1);
            const float tx = fx - x0;
            const float a = grid[y0 * gw + x0] * (1 - tx) + grid[y0 * gw + x1] * tx;
            const float b = grid[y1 * gw + x0] * (1 - tx) + grid[y1 * gw + x1] * tx;
            out[x] = a * (1 - ty) + b * ty;
        }
    }
};

SkyModel modelSky(const Binned& img) {
    SkyModel m;
    m.gw = std::max(1, img.w / SkyModel::kTile);
    m.gh = std::max(1, img.h / SkyModel::kTile);
    m.level.resize(static_cast<size_t>(m.gw) * m.gh);
    m.sigma.resize(m.level.size());
    ParallelPool::instance().parallelFor(0, m.gh, [&](int t0, int t1) {
        std::vector<float> vals;
        for (int ty = t0; ty < t1; ++ty) {
            for (int tx = 0; tx < m.gw; ++tx) {
                vals.clear();
                for (int y = ty * SkyModel::kTile; y < (ty + 1) * SkyModel::kTile; ++y) {
                    for (int x = tx * SkyModel::kTile + (y & 1); x < (tx + 1) * SkyModel::kTile; x += 2) {
                        if (y < img.h && x < img.w) vals.push_back(img.lum[static_cast<size_t>(y) * img.w + x]);
                    }
                }
                const float med = medianOf(vals);
                for (float& v : vals) v = std::abs(v - med);
                m.level[ty * m.gw + tx] = med;
                m.sigma[ty * m.gw + tx] = std::max(1.4826f * medianOf(vals), 2e-5f);
            }
        }
    }, 1);
    // 3x3 median removes tiles dominated by a bright star or a tree edge.
    for (auto* grid : {&m.level, &m.sigma}) {
        std::vector<float> src = *grid, win;
        for (int y = 0; y < m.gh; ++y) {
            for (int x = 0; x < m.gw; ++x) {
                win.clear();
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx, ny = y + dy;
                    if (nx >= 0 && ny >= 0 && nx < m.gw && ny < m.gh) win.push_back(src[ny * m.gw + nx]);
                }
                (*grid)[y * m.gw + x] = medianOf(win);
            }
        }
    }
    return m;
}

// Centroid and shape at frame resolution using adaptive Gaussian-weighted moments. The weight's own
// width is divided back out, so the result does not depend on the window size.
template <typename Src>
bool measureStar(const Src& src, int width, int height, float guessX, float guessY, int box, float skew, Star& out) {
    const int R = 3 * box + 4;
    const int cx = static_cast<int>(std::lround(guessX)), cy = static_cast<int>(std::lround(guessY));
    if (cx < R + 1 || cy < R + 1 || cx >= width - R - 1 || cy >= height - R - 1) return false;
    const int n = 2 * R + 1;
    float win[41 * 41];
    if (n > 41) return false;
    float ring[4 * 41];
    int nRing = 0;
    for (int y = 0; y < n; ++y) {
        size_t i = (static_cast<size_t>(cy - R + y) * width + (cx - R)) * 3;
        for (int x = 0; x < n; ++x, i += 3) {
            const float l = kLumR * src.value(i) + kLumG * src.value(i + 1) + kLumB * src.value(i + 2);
            win[y * n + x] = l;
            if (y == 0 || y == n - 1 || x == 0 || x == n - 1) ring[nRing++] = l;
        }
    }
    std::nth_element(ring, ring + nRing / 2, ring + nRing);
    const float bg = ring[nRing / 2];

    // Peak near the guess, and a hot-pixel test: optics always spread a real star onto its neighbours.
    int px = R, py = R;
    float peak = -1.0f;
    for (int y = R - box - 1; y <= R + box + 1; ++y) for (int x = R - box - 1; x <= R + box + 1; ++x) {
        if (win[y * n + x] > peak) { peak = win[y * n + x]; px = x; py = y; }
    }
    const float amp = peak - bg;
    if (amp <= 0.0f) return false;
    const float around = 0.25f * (win[py * n + px - 1] + win[py * n + px + 1] + win[(py - 1) * n + px] + win[(py + 1) * n + px]) - bg;
    if (around < 0.10f * amp) return false;

    double x0 = px, y0 = py;
    double wxx = 0.18 * R * R, wyy = wxx, wxy = 0.0; // weight covariance, starts wide
    double sxx = 0, syy = 0, sxy = 0, flux = 0;
    for (int it = 0; it < 8; ++it) {
        const double det = wxx * wyy - wxy * wxy;
        const double ia = wyy / det, ib = -wxy / det, ic = wxx / det;
        double s = 0, sx = 0, sy = 0, mxx = 0, myy = 0, mxy = 0;
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) {
            const double dx = x - x0, dy = y - y0;
            const double q = ia * dx * dx + 2 * ib * dx * dy + ic * dy * dy;
            if (q > 12.0) continue;
            const double v = (win[y * n + x] - bg) * std::exp(-0.5 * q);
            s += v; sx += v * dx; sy += v * dy;
            mxx += v * dx * dx; myy += v * dy * dy; mxy += v * dx * dy;
        }
        if (s <= 0) return false;
        const double ex = sx / s, ey = sy / s;
        x0 += 2.0 * ex; // the weight halves the apparent offset for a matched Gaussian
        y0 += 2.0 * ey;
        if (std::abs(x0 - px) > box + 2.5 || std::abs(y0 - py) > box + 2.5) return false;
        mxx = std::max(0.05, mxx / s - ex * ex); myy = std::max(0.05, myy / s - ey * ey); mxy = mxy / s - ex * ey;
        // C^-1 = M^-1 - W^-1
        const double md = mxx * myy - mxy * mxy;
        if (md <= 1e-6) return false;
        const double pa = myy / md - ia, pb = -mxy / md - ib, pc = mxx / md - ic, pd = pa * pc - pb * pb;
        if (pd <= 1e-9 || pa <= 0 || pc <= 0) return false; // no convergence: extended or noise
        sxx = pc / pd; syy = pa / pd; sxy = -pb / pd;
        flux = s;
        const double cap = 0.35 * R * R;
        wxx = std::clamp(sxx, 0.5, cap); wyy = std::clamp(syy, 0.5, cap);
        wxy = std::clamp(sxy, -0.95 * std::sqrt(wxx * wyy), 0.95 * std::sqrt(wxx * wyy));
        if (it >= 3 && std::abs(ex) + std::abs(ey) < 0.003) break;
    }
    sxy -= skew;
    const double tr = sxx + syy, disc = std::sqrt((sxx - syy) * (sxx - syy) + 4 * sxy * sxy);
    const double l1 = 0.5 * (tr + disc), l2 = std::max(0.02, 0.5 * (tr - disc));
    if (!(l1 > 0) || l1 > 0.6 * R * R) return false;
    out.x = static_cast<float>(cx - R + x0);
    out.y = static_cast<float>(cy - R + y0);
    out.flux = static_cast<float>(flux);
    out.peak = peak;
    out.fwhm = static_cast<float>(2.35482 * std::sqrt(0.5 * (l1 + l2)));
    out.eccentricity = static_cast<float>(std::sqrt(std::clamp(1.0 - l2 / l1, 0.0, 0.999)));
    out.angleRad = static_cast<float>(0.5 * std::atan2(2.0 * sxy, sxx - syy));
    return true;
}

template <typename Src>
void detectImpl(const Src& src, int width, int height, const MaskMap* skyMask, float skew, const QualityThresholds& th,
                std::vector<Star>& outStars, FrameQuality& q) {
    outStars.clear();
    q = FrameQuality{};
    q.rejectReason = RejectReason::TOO_FEW_STARS;
    if (width < 64 || height < 64) return;

    const Binned img = binFrame(src, width, height, 2000);
    const SkyModel sky = modelSky(img);
    const bool useMask = skyMask && !skyMask->empty();

    std::vector<uint8_t> mask;
    if (useMask) {
        mask.resize(static_cast<size_t>(img.w) * img.h);
        parallelForRows(img.h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) skyMask->sampleRow((y + 0.5f) / img.h, img.w, &mask[static_cast<size_t>(y) * img.w]);
        });
    }

    // Sky level per channel (medians over the sky region)
    {
        std::vector<float> s[3];
        const size_t n = img.lum.size(), step = std::max<size_t>(1, n / 20011);
        for (size_t i = 0; i < n; i += step) {
            if (useMask && mask[i] < 200) continue;
            s[0].push_back(img.r[i]); s[1].push_back(img.g[i]); s[2].push_back(img.b[i]);
        }
        if (s[0].size() < 50) return;
        for (int c = 0; c < 3; ++c) q.skyRgb[c] = medianOf(s[c]);
        q.skyBackground = kLumR * q.skyRgb[0] + kLumG * q.skyRgb[1] + kLumB * q.skyRgb[2];
    }

    struct Peak { float x, y, snr, flux; };
    std::vector<Peak> peaks;
    std::mutex peaksMutex;
    const int margin = 6;
    parallelForRows(img.h - 2 * margin, [&](int a, int b) {
        std::vector<float> level(img.w), sigma(img.w);
        std::vector<Peak> local;
        for (int y = a + margin; y < b + margin; ++y) {
            sky.sampleRow(sky.level, y, img.w, level.data());
            sky.sampleRow(sky.sigma, y, img.w, sigma.data());
            const float* p = &img.lum[static_cast<size_t>(y) * img.w];
            for (int x = margin; x < img.w - margin; ++x) {
                const float v = p[x], over = v - level[x];
                if (over < th.starDetectSigma * sigma[x]) continue;
                if (useMask && mask[static_cast<size_t>(y) * img.w + x] < 250) continue;
                bool isMax = true;
                for (int dy = -2; dy <= 2 && isMax; ++dy) for (int dx = -2; dx <= 2; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const float o = p[x + dx + dy * img.w];
                    if (o > v || (o == v && (dy < 0 || (dy == 0 && dx < 0)))) { isMax = false; break; } // ties: first wins
                }
                if (!isMax) continue;
                float flux = 0;
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) flux += p[x + dx + dy * img.w] - level[x];
                local.push_back({(x + 0.5f) * img.box - 0.5f, (y + 0.5f) * img.box - 0.5f, over / sigma[x], flux});
            }
        }
        std::lock_guard<std::mutex> lock(peaksMutex);
        peaks.insert(peaks.end(), local.begin(), local.end());
    });

    // Brightest first with a per-cell quota, so the alignment is constrained across the whole sky and not
    // just by the crowded core of the Milky Way.
    std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
        return a.flux != b.flux ? a.flux > b.flux : (a.y != b.y ? a.y < b.y : a.x < b.x);
    });
    constexpr int kCells = 8, kPerCell = 14;
    std::array<int, kCells * kCells> used{};
    std::vector<Peak> chosen;
    for (const Peak& p : peaks) {
        int& n = used[std::min(kCells - 1, static_cast<int>(p.y * kCells / height)) * kCells + std::min(kCells - 1, static_cast<int>(p.x * kCells / width))];
        if (n < kPerCell) { ++n; chosen.push_back(p); }
    }
    std::vector<Star> measured(chosen.size());
    std::vector<uint8_t> good(chosen.size(), 0);
    ParallelPool::instance().parallelFor(0, static_cast<int>(chosen.size()), [&](int a, int b) {
        for (int i = a; i < b; ++i) good[i] = measureStar(src, width, height, chosen[i].x, chosen[i].y, img.box, skew, measured[i]);
    }, 16);
    int passed = 0;
    for (size_t i = 0; i < chosen.size(); ++i) {
        if (!good[i]) continue;
        ++passed;
        measured[i].flux = chosen[i].flux;
        outStars.push_back(measured[i]);
    }
    // Scale the raw detection count by the share that survived measurement.
    q.starCount = chosen.empty() ? 0 : static_cast<int>(static_cast<double>(peaks.size()) * passed / chosen.size());
    if (outStars.empty()) return;

    // Shape statistics from bright but unsaturated stars. Elongation is averaged as a vector within each
    // cell of a 3x3 grid: pixel noise points every which way and cancels, real trailing does not. The
    // median over cells ignores lens coma in the corners and still sees rotation around the pole.
    std::vector<float> fwhm;
    struct Shape { float e2 = 0, f2 = 0; int n = 0; };
    std::array<Shape, 9> cells{};
    for (const Star& s : outStars) {
        if (s.peak > 0.85f) continue;
        fwhm.push_back(s.fwhm);
        const float r = 1.0f - s.eccentricity * s.eccentricity; // minor/major variance ratio
        const float eps = (1.0f - r) / (1.0f + r);
        Shape& c = cells[std::min(2, static_cast<int>(s.y * 3 / height)) * 3 + std::min(2, static_cast<int>(s.x * 3 / width))];
        c.e2 += eps * std::cos(2 * s.angleRad);
        c.f2 += eps * std::sin(2 * s.angleRad);
        c.n++;
        if (fwhm.size() >= 300) break;
    }
    if (fwhm.empty()) for (const Star& s : outStars) fwhm.push_back(s.fwhm);
    q.medianFwhm = medianOf(fwhm) * 4000.0f / std::max(width, height);
    std::vector<float> elong;
    float vx = 0, vy = 0;
    for (const Shape& c : cells) {
        if (c.n < 4) continue;
        elong.push_back(std::hypot(c.e2, c.f2) / c.n);
        vx += c.e2;
        vy += c.f2;
    }
    if (!elong.empty()) {
        const float eps = medianOf(elong);
        q.medianEccentricity = std::sqrt(std::clamp(2.0f * eps / (1.0f + eps), 0.0f, 0.999f));
        q.medianAngleRad = 0.5f * std::atan2(vy, vx);
    }

    const float starTerm = std::clamp(q.starCount / 150.0f, 0.0f, 1.0f) * 25.0f;
    const float sharpTerm = std::clamp(1.0f - (q.medianFwhm - 1.0f) / std::max(0.5f, th.maxFwhm - 1.0f), 0.0f, 1.0f) * 40.0f;
    const float roundTerm = std::clamp(1.0f - q.medianEccentricity / std::max(0.2f, th.maxEccentricity), 0.0f, 1.0f) * 20.0f + 5.0f;
    const float darkTerm = std::clamp(1.0f - q.skyBackground / std::max(0.05f, th.maxSkyBackground), 0.0f, 1.0f) * 10.0f;
    q.qualityScore = std::clamp(starTerm + sharpTerm + roundTerm + darkTerm, 0.0f, 100.0f);

    if (q.skyBackground > th.maxSkyBackground) q.rejectReason = RejectReason::CLOUDY_OR_BRIGHT;
    else if (q.starCount < th.minStars) q.rejectReason = RejectReason::TOO_FEW_STARS;
    else if (q.medianEccentricity > th.maxEccentricity) q.rejectReason = RejectReason::TRAILED;
    else if (q.medianFwhm > th.maxFwhm) q.rejectReason = RejectReason::BLURRY;
    else q.rejectReason = RejectReason::OK;
}

// --- Model fitting ---
struct Pair { double rx, ry, tx, ty; };

template <int N>
bool solve(double (&A)[N][N], double (&b)[N]) {
    for (int col = 0; col < N; ++col) {
        int piv = col;
        for (int r = col + 1; r < N; ++r) if (std::abs(A[r][col]) > std::abs(A[piv][col])) piv = r;
        if (std::abs(A[piv][col]) < 1e-12) return false;
        if (piv != col) { std::swap(A[piv], A[col]); std::swap(b[piv], b[col]); }
        const double d = 1.0 / A[col][col];
        for (int r = 0; r < N; ++r) {
            if (r == col) continue;
            const double f = A[r][col] * d;
            for (int c = col; c < N; ++c) A[r][c] -= f * A[col][c];
            b[r] -= f * b[col];
        }
    }
    for (int i = 0; i < N; ++i) b[i] /= A[i][i];
    return true;
}

// Least-squares fit in coordinates centred and scaled by a common factor, for conditioning.
bool fitModel(const Pair* p, size_t n, AlignmentModel model, Homography& out) {
    if (n < (model == AlignmentModel::AFFINE ? 3u : 4u)) return false;
    double cx = 0, cy = 0, ux = 0, uy = 0, spread = 0;
    for (size_t i = 0; i < n; ++i) { cx += p[i].tx; cy += p[i].ty; ux += p[i].rx; uy += p[i].ry; }
    cx /= n; cy /= n; ux /= n; uy /= n;
    for (size_t i = 0; i < n; ++i) spread += std::hypot(p[i].tx - cx, p[i].ty - cy);
    if (spread < 1e-6) return false;
    const double s = 1.41421356 * n / spread;

    double h[9];
    if (model == AlignmentModel::AFFINE) {
        double A[3][3] = {}, A2[3][3], bx[3] = {}, by[3] = {};
        for (size_t i = 0; i < n; ++i) {
            const double v[3] = {(p[i].tx - cx) * s, (p[i].ty - cy) * s, 1.0};
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) A[r][c] += v[r] * v[c];
                bx[r] += v[r] * (p[i].rx - ux) * s;
                by[r] += v[r] * (p[i].ry - uy) * s;
            }
        }
        std::memcpy(A2, A, sizeof A);
        if (!solve(A, bx) || !solve(A2, by)) return false;
        const double t[9] = {bx[0], bx[1], bx[2], by[0], by[1], by[2], 0, 0, 1};
        std::memcpy(h, t, sizeof h);
    } else {
        double A[8][8] = {}, b[8] = {};
        for (size_t i = 0; i < n; ++i) {
            const double x = (p[i].tx - cx) * s, y = (p[i].ty - cy) * s, u = (p[i].rx - ux) * s, v = (p[i].ry - uy) * s;
            const double r1[8] = {x, y, 1, 0, 0, 0, -u * x, -u * y}, r2[8] = {0, 0, 0, x, y, 1, -v * x, -v * y};
            for (int r = 0; r < 8; ++r) {
                for (int c = 0; c < 8; ++c) A[r][c] += r1[r] * r1[c] + r2[r] * r2[c];
                b[r] += r1[r] * u + r2[r] * v;
            }
        }
        if (!solve(A, b)) return false;
        std::memcpy(h, b, sizeof b);
        h[8] = 1;
    }
    // Undo normalisation: H = Tr^-1 * h * Tt
    double t[9];
    for (int r = 0; r < 3; ++r) {
        t[r * 3] = h[r * 3] * s;
        t[r * 3 + 1] = h[r * 3 + 1] * s;
        t[r * 3 + 2] = h[r * 3 + 2] - (h[r * 3] * cx + h[r * 3 + 1] * cy) * s;
    }
    for (int c = 0; c < 3; ++c) {
        out.m[c] = t[c] / s + ux * t[6 + c];
        out.m[3 + c] = t[3 + c] / s + uy * t[6 + c];
        out.m[6 + c] = t[6 + c];
    }
    if (std::abs(out.m[8]) < 1e-12) return false;
    for (int i = 0; i < 9; ++i) out.m[i] /= (i == 8 ? 1.0 : out.m[8]);
    out.m[8] = 1.0;
    out.valid = true;
    return true;
}

// Between frames of one sequence the sky only rotates and shifts. Anything that also zooms, shears or
// folds the frame is a false match, and would smear the stack.
bool plausible(const Homography& h, int w, int ht) {
    const double px[4] = {0, double(w), double(w), 0}, py[4] = {0, 0, double(ht), double(ht)};
    double x[4], y[4];
    for (int i = 0; i < 4; ++i) {
        if (h.m[6] * px[i] + h.m[7] * py[i] + h.m[8] <= 0.2) return false;
        h.apply(px[i], py[i], x[i], y[i]);
    }
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) & 3;
        const double ratio = std::hypot(x[j] - x[i], y[j] - y[i]) / std::hypot(px[j] - px[i], py[j] - py[i]);
        if (ratio < 0.6 || ratio > 1.7) return false;
    }
    double area = 0;
    for (int i = 0; i < 4; ++i) { const int j = (i + 1) & 3; area += x[i] * y[j] - x[j] * y[i]; }
    area = 0.5 * area / (double(w) * ht);
    return area > 0.6 && area < 1.7;
}

struct Triangle { int v[3]; float r1, r2; };

std::vector<Triangle> buildTriangles(const std::vector<Star>& s, int n, float minSide) {
    std::vector<Triangle> out;
    out.reserve(static_cast<size_t>(n) * (n - 1) * (n - 2) / 6);
    for (int i = 0; i < n; ++i) for (int j = i + 1; j < n; ++j) for (int k = j + 1; k < n; ++k) {
        struct Edge { float len; int opp; } e[3] = {
            {std::hypot(s[j].x - s[k].x, s[j].y - s[k].y), i},
            {std::hypot(s[k].x - s[i].x, s[k].y - s[i].y), j},
            {std::hypot(s[i].x - s[j].x, s[i].y - s[j].y), k}};
        if (e[0].len > e[1].len) std::swap(e[0], e[1]);
        if (e[1].len > e[2].len) std::swap(e[1], e[2]);
        if (e[0].len > e[1].len) std::swap(e[0], e[1]);
        if (e[0].len < minSide) continue;
        const float r1 = e[1].len / e[2].len, r2 = e[0].len / e[2].len;
        // Near-isosceles triangles have ambiguous vertex order; slivers have unstable shape.
        if (r2 < 0.12f || r1 > 0.985f || e[0].len / e[1].len > 0.985f || r1 + r2 < 1.03f) continue;
        out.push_back({{e[0].opp, e[1].opp, e[2].opp}, r1, r2});
    }
    return out;
}

} // namespace

void detectStarsAndQuality(const Frame& f, const MaskMap* m, const QualityThresholds& t, std::vector<Star>& s, FrameQuality& q) {
    detectImpl(CodeSource{f.rgb.data()}, f.width, f.height, m, f.binSkew, t, s, q);
}
void detectStarsAndQuality(const float* rgb, int w, int h, const MaskMap* m, const QualityThresholds& t, std::vector<Star>& s, FrameQuality& q) {
    detectImpl(FloatSource{rgb}, w, h, m, 0.0f, t, s, q);
}

Homography alignStars(const std::vector<Star>& ref, const std::vector<Star>& tgt, AlignmentModel model, int frameW, int frameH) {
    Homography none;
    const int minSample = model == AlignmentModel::AFFINE ? 3 : 4;
    constexpr int kMatch = 45;
    const int nR = std::min<int>(ref.size(), kMatch), nT = std::min<int>(tgt.size(), kMatch);
    if (nR < 6 || nT < 6) return none;
    const float scale = std::max(frameW, frameH) / 4000.0f;

    const auto triR = buildTriangles(ref, nR, 40.0f * scale), triT = buildTriangles(tgt, nT, 40.0f * scale);
    if (triR.empty() || triT.empty()) return none;

    // Bucket reference triangles by shape, then let similar triangles vote for star pairs.
    constexpr int kBins = 160;
    constexpr float kTol = 0.0045f;
    static_assert(kTol < 1.0f / kBins, "neighbouring bins must cover the tolerance");
    auto bin = [](float r) { return std::clamp(static_cast<int>(r * kBins), 0, kBins - 1); };
    std::vector<int> head(kBins * kBins + 1, 0), order(triR.size());
    for (const auto& t : triR) head[bin(t.r1) * kBins + bin(t.r2) + 1]++;
    std::partial_sum(head.begin(), head.end(), head.begin());
    {
        std::vector<int> fill = head;
        for (size_t i = 0; i < triR.size(); ++i) order[fill[bin(triR[i].r1) * kBins + bin(triR[i].r2)]++] = static_cast<int>(i);
    }
    std::vector<int> votes(static_cast<size_t>(nR) * nT, 0);
    for (const auto& t : triT) {
        const int b1 = bin(t.r1), b2 = bin(t.r2);
        for (int i = std::max(0, b1 - 1); i <= std::min(kBins - 1, b1 + 1); ++i) {
            const int lo = head[i * kBins + std::max(0, b2 - 1)], hi = head[i * kBins + std::min(kBins - 1, b2 + 1) + 1];
            for (int k = lo; k < hi; ++k) {
                const auto& r = triR[order[k]];
                if (std::abs(r.r1 - t.r1) < kTol && std::abs(r.r2 - t.r2) < kTol) for (int v = 0; v < 3; ++v) votes[r.v[v] * nT + t.v[v]]++;
            }
        }
    }

    // Keep mutual best matches only
    std::vector<std::pair<int, Pair>> cand;
    for (int r = 0; r < nR; ++r) {
        const int* row = &votes[static_cast<size_t>(r) * nT];
        const int t = static_cast<int>(std::max_element(row, row + nT) - row);
        if (row[t] < 3) continue;
        bool mutual = true;
        for (int o = 0; o < nR && mutual; ++o) mutual = o == r || votes[static_cast<size_t>(o) * nT + t] < row[t];
        if (mutual) cand.push_back({row[t], {ref[r].x, ref[r].y, tgt[t].x, tgt[t].y}});
    }
    if (static_cast<int>(cand.size()) < minSample + 1) return none;
    std::sort(cand.begin(), cand.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<Pair> pairs;
    for (const auto& c : cand) pairs.push_back(c.second);

    auto residual = [](const Homography& h, const Pair& p) {
        double x, y;
        h.apply(p.tx, p.ty, x, y);
        return std::hypot(x - p.rx, y - p.ry);
    };

    // RANSAC on a 4-parameter-stable affine model first: it needs fewer points and tolerates a poor seed.
    std::mt19937 rng(42);
    Homography best;
    int bestCount = 0;
    const double coarse = 6.0 * scale;
    const int n = static_cast<int>(pairs.size());
    for (int it = 0; it < 500; ++it) {
        Pair s[3];
        int pick[3];
        pick[0] = static_cast<int>(rng() % n);
        do pick[1] = static_cast<int>(rng() % n); while (pick[1] == pick[0]);
        do pick[2] = static_cast<int>(rng() % n); while (pick[2] == pick[0] || pick[2] == pick[1]);
        for (int k = 0; k < 3; ++k) s[k] = pairs[pick[k]];
        Homography h;
        if (!fitModel(s, 3, AlignmentModel::AFFINE, h) || !plausible(h, frameW, frameH)) continue;
        int count = 0;
        for (const auto& p : pairs) count += residual(h, p) < coarse;
        if (count > bestCount) { bestCount = count; best = h; }
    }
    if (bestCount < minSample + 1) return none;

    // Refine against every star, tightening the match radius as the model improves.
    constexpr int kGrid = 64;
    std::vector<std::vector<int>> grid(kGrid * kGrid);
    auto cell = [&](double v, int size) { return std::clamp(static_cast<int>(v * kGrid / size), 0, kGrid - 1); };
    for (size_t i = 0; i < ref.size(); ++i) grid[cell(ref[i].y, frameH) * kGrid + cell(ref[i].x, frameW)].push_back(static_cast<int>(i));

    std::vector<Pair> matched;
    const double radii[] = {8.0, 5.0, 3.0, 2.0, 1.5, 1.5};
    for (size_t step = 0; step < std::size(radii); ++step) {
        const double rad = radii[step] * scale;
        matched.clear();
        for (const Star& t : tgt) {
            double x, y;
            best.apply(t.x, t.y, x, y);
            if (x < -rad || y < -rad || x > frameW + rad || y > frameH + rad) continue;
            double bd = rad, second = 1e9;
            int bi = -1;
            for (int gy = cell(y - rad, frameH); gy <= cell(y + rad, frameH); ++gy) for (int gx = cell(x - rad, frameW); gx <= cell(x + rad, frameW); ++gx) {
                for (int i : grid[gy * kGrid + gx]) {
                    const double d = std::hypot(ref[i].x - x, ref[i].y - y);
                    if (d < bd) { second = bd; bd = d; bi = i; }
                    else second = std::min(second, d);
                }
            }
            if (bi >= 0 && (second > 2 * bd || second >= rad)) matched.push_back({ref[bi].x, ref[bi].y, t.x, t.y});
        }
        // Eight free parameters need a well-spread set; stay affine until there are plenty of matches.
        const bool projective = model == AlignmentModel::HOMOGRAPHY && step >= 1 && matched.size() >= 16;
        Homography h;
        if (static_cast<int>(matched.size()) < std::max(6, minSample) ||
            !fitModel(matched.data(), matched.size(), projective ? AlignmentModel::HOMOGRAPHY : AlignmentModel::AFFINE, h) ||
            !plausible(h, frameW, frameH)) return none;
        best = h;
    }
    double sum = 0;
    for (const auto& p : matched) { const double r = residual(best, p); sum += r * r; }
    best.inliers = static_cast<int>(matched.size());
    best.rms = static_cast<float>(std::sqrt(sum / matched.size()));
    // A chance alignment picks up few of the stars it should; a real one finds most of them.
    if (best.inliers < 8 || best.inliers < 0.12 * std::min(ref.size(), tgt.size())) return none;
    return best;
}

bool detectSkyMask(const Frame& frame, int gridLongEdge, MaskMap& out) {
    const Binned img = binFrame(CodeSource{frame.rgb.data()}, frame.width, frame.height, 2 * gridLongEdge);
    // Median of each 2x2 step row pair suppresses stars; work on log brightness so contrast is relative.
    const int w = img.w / 2, h = img.h / 2;
    if (w < 32 || h < 32) return false;
    std::vector<float> chan[3];
    for (int c = 0; c < 3; ++c) {
        const std::vector<float>& s = c == 0 ? img.r : (c == 1 ? img.g : img.b);
        chan[c].resize(static_cast<size_t>(w) * h);
        parallelForRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) for (int x = 0; x < w; ++x) {
                float win[16];
                int n = 0;
                for (int dy = -1; dy <= 2; ++dy) for (int dx = -1; dx <= 2; ++dx) {
                    const int sx = std::clamp(2 * x + dx, 0, img.w - 1), sy = std::clamp(2 * y + dy, 0, img.h - 1);
                    win[n++] = s[static_cast<size_t>(sy) * img.w + sx];
                }
                std::nth_element(win, win + 7, win + 16);
                chan[c][static_cast<size_t>(y) * w + x] = std::log(std::max(win[7], 0.0f) + 0.0015f);
            }
        });
    }

    // For each column, score every row as "horizon here" by the contrast between the strips just above and
    // below, then find the smoothest strong path from left to right (dynamic programming).
    const int strip = std::max(3, h / 45);
    std::vector<float> score(static_cast<size_t>(w) * h, 0.0f);
    ParallelPool::instance().parallelFor(0, w, [&](int x0, int x1) {
        std::vector<float> pre(h + 1);
        for (int x = x0; x < x1; ++x) {
            for (const auto& ch : chan) {
                pre[0] = 0;
                for (int y = 0; y < h; ++y) pre[y + 1] = pre[y] + ch[static_cast<size_t>(y) * w + x];
                for (int y = strip; y <= h - strip; ++y) {
                    const float diff = (pre[y] - pre[y - strip]) - (pre[y + strip] - pre[y]);
                    score[static_cast<size_t>(std::min(y, h - 1)) * w + x] += std::abs(diff) / (3.0f * strip);
                }
            }
        }
    }, 16);

    const int reach = 6;
    const float bend = 0.05f;
    std::vector<float> cost(static_cast<size_t>(w) * h);
    std::vector<int8_t> from(static_cast<size_t>(w) * h, 0);
    for (int y = 0; y < h; ++y) cost[static_cast<size_t>(y) * w] = score[static_cast<size_t>(y) * w];
    for (int x = 1; x < w; ++x) for (int y = 0; y < h; ++y) {
        float bestV = -1e9f;
        int bestD = 0;
        for (int d = -reach; d <= reach; ++d) {
            const int py = y + d;
            if (py < 0 || py >= h) continue;
            const float v = cost[static_cast<size_t>(py) * w + x - 1] - bend * std::abs(d);
            if (v > bestV) { bestV = v; bestD = d; }
        }
        cost[static_cast<size_t>(y) * w + x] = bestV + score[static_cast<size_t>(y) * w + x];
        from[static_cast<size_t>(y) * w + x] = static_cast<int8_t>(bestD);
    }
    std::vector<int> path(w);
    int y = 0;
    for (int i = 1; i < h; ++i) if (cost[static_cast<size_t>(i) * w + w - 1] > cost[static_cast<size_t>(y) * w + w - 1]) y = i;
    for (int x = w - 1; x >= 0; --x) {
        path[x] = y;
        y += from[static_cast<size_t>(y) * w + x];
    }

    std::vector<float> along(w);
    double mean = 0;
    for (int x = 0; x < w; ++x) {
        along[x] = score[static_cast<size_t>(path[x]) * w + x];
        mean += path[x];
    }
    mean /= w;
    std::vector<float> sorted = along;
    std::nth_element(sorted.begin(), sorted.begin() + w / 5, sorted.end());
    // A horizon is a strong edge nearly everywhere, not just where the Milky Way or a cloud ends.
    const bool found = sorted[w / 5] > 0.35f && mean > 0.12 * h && mean < 0.97 * h;

    // The wide strips place the edge to within a few cells; a narrow contrast test sharpens it. The mask
    // then errs one cell towards the sky, because a sliver of frozen sky is invisible but a sliver of
    // hillside dragged along with the stars is not.
    if (found) {
        std::vector<int> fine(w);
        for (int x = 0; x < w; ++x) {
            float bestV = -1.0f;
            fine[x] = path[x];
            for (int yy = std::max(2, path[x] - strip); yy <= std::min(h - 2, path[x] + strip); ++yy) {
                float v = 0;
                for (const auto& ch : chan) {
                    const float* c = &ch[static_cast<size_t>(yy) * w + x];
                    v += std::abs(c[-w] + c[-2 * w] - c[0] - c[w]);
                }
                if (v > bestV) { bestV = v; fine[x] = yy; }
            }
        }
        for (int x = 0; x < w; ++x) { // median of 5 drops stray columns (a star or tree tip at the edge)
            int win[5];
            for (int k = -2; k <= 2; ++k) win[k + 2] = fine[std::clamp(x + k, 0, w - 1)];
            std::nth_element(win, win + 2, win + 5);
            path[x] = std::max(0, win[2] - 1);
        }
    }

    out.width = w;
    out.height = h;
    out.v.assign(static_cast<size_t>(w) * h, 255);
    if (found) for (int yy = 0; yy < h; ++yy) for (int x = 0; x < w; ++x) out.v[static_cast<size_t>(yy) * w + x] = yy < path[x] ? 255 : 0;
    return found;
}

} // namespace darksky
