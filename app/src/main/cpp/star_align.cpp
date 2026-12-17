#include "star_align.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <unordered_map>

namespace darksky {

// --- Homography helpers ---
Homography Homography::inverse() const {
    Homography inv;
    double a = m[0], b = m[1], c = m[2];
    double d = m[3], e = m[4], f = m[5];
    double g = m[6], h = m[7], i = m[8];

    double c00 = e * i - f * h;
    double c01 = -(d * i - f * g);
    double c02 = d * h - e * g;
    double c10 = -(b * i - c * h);
    double c11 = a * i - c * g;
    double c12 = -(a * h - b * g);
    double c20 = b * f - c * e;
    double c21 = -(a * f - c * d);
    double c22 = a * e - b * d;

    double det = a * c00 + b * c01 + c * c02;
    if (std::abs(det) < 1e-12) {
        inv.valid = false;
        return inv;
    }
    double invDet = 1.0 / det;
    inv.m[0] = c00 * invDet; inv.m[1] = c10 * invDet; inv.m[2] = c20 * invDet;
    inv.m[3] = c01 * invDet; inv.m[4] = c11 * invDet; inv.m[5] = c21 * invDet;
    inv.m[6] = c02 * invDet; inv.m[7] = c12 * invDet; inv.m[8] = c22 * invDet;
    inv.inliers = inliers;
    inv.valid = valid;
    return inv;
}

void Homography::apply(double x, double y, double& ox, double& oy) const {
    double w = m[6] * x + m[7] * y + m[8];
    if (std::abs(w) < 1e-12) {
        ox = x;
        oy = y;
        return;
    }
    ox = (m[0] * x + m[1] * y + m[2]) / w;
    oy = (m[3] * x + m[4] * y + m[5]) / w;
}

static float medianOf(std::vector<float>& vals) {
    if (vals.empty()) return 0.0f;
    size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + mid, vals.end());
    return vals[mid];
}

void detectStarsAndQuality(
    const ImageF32& img,
    const std::vector<float>* skyMask,
    const QualityThresholds& thresholds,
    std::vector<Star>& outStars,
    FrameQuality& outQuality
) {
    outStars.clear();
    outQuality = FrameQuality{};
    if (img.empty()) {
        outQuality.rejectReason = RejectReason::DECODE_ERROR;
        return;
    }

    // Downscale to <= 1600px on longest edge for fast, noise-resilient star detection
    int maxDim = std::max(img.width, img.height);
    int stride = std::max(1, maxDim / 1400);
    int w = img.width / stride;
    int h = img.height / stride;
    if (w < 32 || h < 32) {
        outQuality.rejectReason = RejectReason::TOO_FEW_STARS;
        return;
    }

    std::vector<float> lum(static_cast<size_t>(w) * h, 0.0f);
    std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 1);
    const bool useMask = (skyMask != nullptr && skyMask->size() == img.pixelCount());

    std::vector<float> samples;
    samples.reserve(8000);
    int sampleStep = std::max(1, (w * h) / 6000);

    for (int y = 0; y < h; ++y) {
        int sy = y * stride;
        for (int x = 0; x < w; ++x) {
            int sx = x * stride;
            size_t sIdx = static_cast<size_t>(sy) * img.width + sx;
            size_t dIdx = static_cast<size_t>(y) * w + x;
            float r = img.rgb[sIdx * 3];
            float g = img.rgb[sIdx * 3 + 1];
            float b = img.rgb[sIdx * 3 + 2];
            float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            lum[dIdx] = l;
            if (useMask && (*skyMask)[sIdx] < 0.5f) {
                mask[dIdx] = 0;
            } else if ((static_cast<int>(dIdx) % sampleStep) == 0) {
                samples.push_back(l);
            }
        }
    }

    if (samples.size() < 50) {
        outQuality.rejectReason = RejectReason::TOO_FEW_STARS;
        return;
    }

    float bgMedian = medianOf(samples);
    std::vector<float> absDev(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        absDev[i] = std::abs(samples[i] - bgMedian);
    }
    float mad = medianOf(absDev);
    float sigma = std::max(mad * 1.4826f, 1e-4f);
    float detectThresh = bgMedian + thresholds.starDetectSigma * sigma;

    outQuality.skyBackground = bgMedian;

    // Find local maxima in 5x5 neighborhood
    std::vector<Star> candidates;
    candidates.reserve(512);
    const int margin = 8;

    for (int y = margin; y < h - margin; ++y) {
        for (int x = margin; x < w - margin; ++x) {
            size_t idx = static_cast<size_t>(y) * w + x;
            if (!mask[idx]) continue;
            float v = lum[idx];
            if (v < detectThresh) continue;

            // Check 5x5 local max
            bool isMax = true;
            for (int dy = -2; dy <= 2 && isMax; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    if (lum[static_cast<size_t>(y + dy) * w + (x + dx)] > v) {
                        isMax = false;
                        break;
                    }
                }
            }
            if (!isMax) continue;

            // Reject single hot pixels: require at least 2 of 4 immediate neighbors above bg + 1.5*sigma
            float neighborMin = bgMedian + 1.5f * sigma;
            int brightNeighbors = 0;
            if (lum[idx - 1] > neighborMin) brightNeighbors++;
            if (lum[idx + 1] > neighborMin) brightNeighbors++;
            if (lum[idx - w] > neighborMin) brightNeighbors++;
            if (lum[idx + w] > neighborMin) brightNeighbors++;
            if (brightNeighbors < 2) continue;

            // Compute local annulus background & intensity-weighted centroid + second moments
            double sumW = 0.0, sumX = 0.0, sumY = 0.0;
            const int rad = 5;
            for (int dy = -rad; dy <= rad; ++dy) {
                for (int dx = -rad; dx <= rad; ++dx) {
                    float val = lum[static_cast<size_t>(y + dy) * w + (x + dx)] - bgMedian;
                    if (val > sigma) {
                        sumW += val;
                        sumX += val * (x + dx);
                        sumY += val * (y + dy);
                    }
                }
            }
            if (sumW <= 1e-6) continue;
            double cx = sumX / sumW;
            double cy = sumY / sumW;

            double mxx = 0.0, myy = 0.0, mxy = 0.0;
            for (int dy = -rad; dy <= rad; ++dy) {
                for (int dx = -rad; dx <= rad; ++dx) {
                    float val = lum[static_cast<size_t>(y + dy) * w + (x + dx)] - bgMedian;
                    if (val > sigma) {
                        double rx = (x + dx) - cx;
                        double ry = (y + dy) - cy;
                        mxx += val * rx * rx;
                        myy += val * ry * ry;
                        mxy += val * rx * ry;
                    }
                }
            }
            mxx /= sumW;
            myy /= sumW;
            mxy /= sumW;

            double trace = mxx + myy;
            double diff = mxx - myy;
            double disc = std::sqrt(std::max(0.0, diff * diff + 4.0 * mxy * mxy));
            double lam1 = std::max(0.1, 0.5 * (trace + disc));
            double lam2 = std::max(0.1, 0.5 * (trace - disc));

            double fwhmProxy = 2.35482 * std::sqrt(0.5 * (lam1 + lam2));
            double ecc = std::sqrt(std::clamp(1.0 - (lam2 / lam1), 0.0, 0.99));
            double angle = 0.5 * std::atan2(2.0 * mxy, diff);

            // Reject huge blobs (e.g., moon/trees/streetlights)
            if (fwhmProxy > 14.0) continue;

            Star s;
            s.x = static_cast<float>(cx * stride);
            s.y = static_cast<float>(cy * stride);
            s.flux = static_cast<float>(sumW);
            s.peak = v;
            s.fwhm = static_cast<float>(fwhmProxy * stride);
            s.eccentricity = static_cast<float>(ecc);
            s.angleRad = static_cast<float>(angle);
            candidates.push_back(s);
        }
    }

    // Sort brightest first and keep top 250 stars
    std::sort(candidates.begin(), candidates.end(), [](const Star& a, const Star& b) {
        return a.flux > b.flux;
    });
    if (candidates.size() > 250) {
        candidates.resize(250);
    }
    outStars = std::move(candidates);
    outQuality.starCount = static_cast<int>(outStars.size());

    if (outStars.empty()) {
        outQuality.rejectReason = RejectReason::TOO_FEW_STARS;
        outQuality.qualityScore = 0.0f;
        return;
    }

    // Compute median FWHM, eccentricity, and trail angle over well-exposed (non-saturated) stars
    std::vector<float> fwhms, eccs, cos2a, sin2a;
    for (const auto& s : outStars) {
        if (s.peak < 0.96f) {
            fwhms.push_back(s.fwhm);
            eccs.push_back(s.eccentricity);
            cos2a.push_back(std::cos(2.0f * s.angleRad));
            sin2a.push_back(std::sin(2.0f * s.angleRad));
        }
    }
    if (fwhms.empty()) {
        for (const auto& s : outStars) {
            fwhms.push_back(s.fwhm);
            eccs.push_back(s.eccentricity);
        }
    }

    outQuality.medianFwhm = medianOf(fwhms);
    outQuality.medianEccentricity = medianOf(eccs);
    if (!cos2a.empty()) {
        float avgCos = std::accumulate(cos2a.begin(), cos2a.end(), 0.0f) / cos2a.size();
        float avgSin = std::accumulate(sin2a.begin(), sin2a.end(), 0.0f) / sin2a.size();
        outQuality.medianAngleRad = 0.5f * std::atan2(avgSin, avgCos);
    }

    // Score 0..100 combining sharpness, roundness, star count, and dark sky background
    float starTerm = std::clamp(outQuality.starCount / 80.0f, 0.0f, 1.0f) * 30.0f;
    float fwhmTerm = std::clamp(1.0f - (outQuality.medianFwhm - 2.0f) / std::max(1.0f, thresholds.maxFwhm), 0.0f, 1.0f) * 35.0f;
    float roundTerm = std::clamp(1.0f - outQuality.medianEccentricity / std::max(0.2f, thresholds.maxEccentricity), 0.0f, 1.0f) * 25.0f;
    float bgTerm = std::clamp(1.0f - outQuality.skyBackground / std::max(0.05f, thresholds.maxSkyBackground), 0.0f, 1.0f) * 10.0f;
    outQuality.qualityScore = std::clamp(starTerm + fwhmTerm + roundTerm + bgTerm, 0.0f, 100.0f);

    // Determine rejection flag
    if (outQuality.starCount < thresholds.minStars) {
        outQuality.rejectReason = RejectReason::TOO_FEW_STARS;
    } else if (outQuality.skyBackground > thresholds.maxSkyBackground) {
        outQuality.rejectReason = RejectReason::CLOUDY_OR_BRIGHT;
    } else if (outQuality.medianEccentricity > thresholds.maxEccentricity) {
        outQuality.rejectReason = RejectReason::TRAILED;
    } else if (outQuality.medianFwhm > thresholds.maxFwhm) {
        outQuality.rejectReason = RejectReason::BLURRY;
    } else {
        outQuality.rejectReason = RejectReason::OK;
    }
}

// --- Linear system solver (Gaussian elimination with partial pivoting) ---
static bool solveLinearSystem(std::vector<std::vector<double>>& A, std::vector<double>& b, std::vector<double>& x) {
    int n = static_cast<int>(b.size());
    x.assign(n, 0.0);
    for (int col = 0; col < n; ++col) {
        int pivot = col;
        double maxVal = std::abs(A[col][col]);
        for (int row = col + 1; row < n; ++row) {
            if (std::abs(A[row][col]) > maxVal) {
                maxVal = std::abs(A[row][col]);
                pivot = row;
            }
        }
        if (maxVal < 1e-12) return false;
        std::swap(A[col], A[pivot]);
        std::swap(b[col], b[pivot]);

        double diag = A[col][col];
        for (int j = col; j < n; ++j) A[col][j] /= diag;
        b[col] /= diag;

        for (int row = 0; row < n; ++row) {
            if (row == col) continue;
            double factor = A[row][col];
            for (int j = col; j < n; ++j) A[row][j] -= factor * A[col][j];
            b[row] -= factor * b[col];
        }
    }
    x = b;
    return true;
}

static bool fitAffine(const std::vector<std::pair<Star, Star>>& pairs, Homography& outH) {
    if (pairs.size() < 3) return false;
    // Solve least squares for [a b tx; c d ty; 0 0 1]
    std::vector<std::vector<double>> AtA(3, std::vector<double>(3, 0.0));
    std::vector<double> Atbx(3, 0.0), Atby(3, 0.0);
    for (const auto& p : pairs) {
        double v[3] = {p.second.x, p.second.y, 1.0};
        for (int i = 0; i < 3; ++i) {
            Atbx[i] += v[i] * p.first.x;
            Atby[i] += v[i] * p.first.y;
            for (int j = 0; j < 3; ++j) {
                AtA[i][j] += v[i] * v[j];
            }
        }
    }
    auto A1 = AtA, A2 = AtA;
    std::vector<double> solX, solY;
    if (!solveLinearSystem(A1, Atbx, solX) || !solveLinearSystem(A2, Atby, solY)) {
        return false;
    }
    outH.m[0] = solX[0]; outH.m[1] = solX[1]; outH.m[2] = solX[2];
    outH.m[3] = solY[0]; outH.m[4] = solY[1]; outH.m[5] = solY[2];
    outH.m[6] = 0.0;     outH.m[7] = 0.0;     outH.m[8] = 1.0;
    outH.valid = true;
    return true;
}

static bool fitHomographyDLT(const std::vector<std::pair<Star, Star>>& pairs, Homography& outH) {
    if (pairs.size() < 4) return false;
    // Normalize coordinates for numerical stability
    double cx1 = 0, cy1 = 0, cx2 = 0, cy2 = 0;
    for (const auto& p : pairs) {
        cx1 += p.first.x; cy1 += p.first.y;
        cx2 += p.second.x; cy2 += p.second.y;
    }
    double invN = 1.0 / pairs.size();
    cx1 *= invN; cy1 *= invN; cx2 *= invN; cy2 *= invN;

    double d1 = 0, d2 = 0;
    for (const auto& p : pairs) {
        d1 += std::hypot(p.first.x - cx1, p.first.y - cy1);
        d2 += std::hypot(p.second.x - cx2, p.second.y - cy2);
    }
    double s1 = (d1 > 1e-6) ? (std::sqrt(2.0) * pairs.size() / d1) : 1.0;
    double s2 = (d2 > 1e-6) ? (std::sqrt(2.0) * pairs.size() / d2) : 1.0;

    // Solve 8x8 normal equations (m[8] = 1)
    std::vector<std::vector<double>> AtA(8, std::vector<double>(8, 0.0));
    std::vector<double> Atb(8, 0.0);

    for (const auto& p : pairs) {
        double x = (p.second.x - cx2) * s2;
        double y = (p.second.y - cy2) * s2;
        double u = (p.first.x - cx1) * s1;
        double v = (p.first.y - cy1) * s1;

        double r1[8] = {x, y, 1, 0, 0, 0, -u * x, -u * y};
        double r2[8] = {0, 0, 0, x, y, 1, -v * x, -v * y};
        for (int i = 0; i < 8; ++i) {
            Atb[i] += r1[i] * u + r2[i] * v;
            for (int j = 0; j < 8; ++j) {
                AtA[i][j] += r1[i] * r1[j] + r2[i] * r2[j];
            }
        }
    }

    std::vector<double> h;
    if (!solveLinearSystem(AtA, Atb, h)) return false;

    // Denormalize: H = T1^-1 * H_norm * T2
    double Hn[9] = {h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], 1.0};
    double T2[9] = {s2, 0, -s2 * cx2, 0, s2, -s2 * cy2, 0, 0, 1};
    double T1inv[9] = {1.0 / s1, 0, cx1, 0, 1.0 / s1, cy1, 0, 0, 1};

    auto mul3 = [](const double A[9], const double B[9], double C[9]) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                C[r * 3 + c] = A[r * 3 + 0] * B[0 * 3 + c] + A[r * 3 + 1] * B[1 * 3 + c] + A[r * 3 + 2] * B[2 * 3 + c];
    };
    double tmp[9];
    mul3(Hn, T2, tmp);
    mul3(T1inv, tmp, outH.m);
    if (std::abs(outH.m[8]) > 1e-12) {
        for (int i = 0; i < 9; ++i) outH.m[i] /= outH.m[8];
    }
    outH.valid = true;
    return true;
}

struct TriangleDesc {
    int i0, i1, i2; // indices ordered opposite sides a <= b <= c
    float r1;       // b / c
    float r2;       // a / c
};

static std::vector<TriangleDesc> buildTriangles(const std::vector<Star>& stars, int maxStars) {
    int n = std::min(static_cast<int>(stars.size()), maxStars);
    std::vector<TriangleDesc> tris;
    tris.reserve(n * n * 2);

    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            for (int k = j + 1; k < n; ++k) {
                float d01 = std::hypot(stars[i].x - stars[j].x, stars[i].y - stars[j].y);
                float d12 = std::hypot(stars[j].x - stars[k].x, stars[j].y - stars[k].y);
                float d20 = std::hypot(stars[k].x - stars[i].x, stars[k].y - stars[i].y);

                // Sort edges ascending: a <= b <= c, tracking opposite vertex
                struct Edge { float len; int opp; };
                Edge e[3] = {{d12, i}, {d20, j}, {d01, k}};
                if (e[0].len > e[1].len) std::swap(e[0], e[1]);
                if (e[1].len > e[2].len) std::swap(e[1], e[2]);
                if (e[0].len > e[1].len) std::swap(e[0], e[1]);

                if (e[2].len < 20.0f) continue; // skip tiny degenerate triangles
                float r1 = e[1].len / e[2].len;
                float r2 = e[0].len / e[2].len;
                if (r2 < 0.12f) continue; // skip nearly collinear triangles

                tris.push_back({e[0].opp, e[1].opp, e[2].opp, r1, r2});
            }
        }
    }
    return tris;
}

Homography alignStars(
    const std::vector<Star>& refStars,
    const std::vector<Star>& targetStars,
    AlignmentModel model,
    double inlierThresholdPx
) {
    Homography best;
    best.valid = false;
    if (refStars.size() < 4 || targetStars.size() < 4) return best;

    const int maxMatchStars = 38;
    int nRef = std::min(static_cast<int>(refStars.size()), maxMatchStars);
    int nTgt = std::min(static_cast<int>(targetStars.size()), maxMatchStars);

    auto refTris = buildTriangles(refStars, nRef);
    auto tgtTris = buildTriangles(targetStars, nTgt);
    if (refTris.empty() || tgtTris.empty()) return best;

    // Spatial hash on (r1, r2) with bin size 0.015
    constexpr float binSize = 0.015f;
    auto hashKey = [](int b1, int b2) -> int { return (b1 << 12) | (b2 & 0xFFF); };

    std::unordered_map<int, std::vector<int>> grid;
    grid.reserve(refTris.size());
    for (int idx = 0; idx < static_cast<int>(refTris.size()); ++idx) {
        int b1 = static_cast<int>(refTris[idx].r1 / binSize);
        int b2 = static_cast<int>(refTris[idx].r2 / binSize);
        grid[hashKey(b1, b2)].push_back(idx);
    }

    // Vote matrix: votes[refIdx * nTgt + tgtIdx]
    std::vector<int> votes(static_cast<size_t>(nRef) * nTgt, 0);
    constexpr float tol = 0.012f;

    for (const auto& t : tgtTris) {
        int b1 = static_cast<int>(t.r1 / binSize);
        int b2 = static_cast<int>(t.r2 / binSize);
        for (int db1 = -1; db1 <= 1; ++db1) {
            for (int db2 = -1; db2 <= 1; ++db2) {
                auto it = grid.find(hashKey(b1 + db1, b2 + db2));
                if (it == grid.end()) continue;
                for (int rIdx : it->second) {
                    const auto& r = refTris[rIdx];
                    if (std::abs(r.r1 - t.r1) < tol && std::abs(r.r2 - t.r2) < tol) {
                        votes[r.i0 * nTgt + t.i0]++;
                        votes[r.i1 * nTgt + t.i1]++;
                        votes[r.i2 * nTgt + t.i2]++;
                    }
                }
            }
        }
    }

    // Extract best 1-to-1 correspondences
    struct Match { int r; int t; int v; };
    std::vector<Match> matches;
    for (int r = 0; r < nRef; ++r) {
        int bestT = -1, bestV = 2;
        for (int t = 0; t < nTgt; ++t) {
            int v = votes[r * nTgt + t];
            if (v > bestV) {
                bestV = v;
                bestT = t;
            }
        }
        if (bestT >= 0) matches.push_back({r, bestT, bestV});
    }

    std::sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.v > b.v; });
    std::vector<bool> usedT(nTgt, false);
    std::vector<std::pair<Star, Star>> corrs;
    for (const auto& m : matches) {
        if (!usedT[m.t]) {
            usedT[m.t] = true;
            corrs.push_back({refStars[m.r], targetStars[m.t]});
        }
    }

    int minSample = (model == AlignmentModel::AFFINE) ? 3 : 4;
    if (static_cast<int>(corrs.size()) < minSample) return best;

    // RANSAC
    std::mt19937 rng(42);
    int bestInliers = 0;
    std::vector<int> bestInlierIndices;
    int iterations = std::min(400, static_cast<int>(corrs.size()) * 12);

    std::vector<int> indices(corrs.size());
    std::iota(indices.begin(), indices.end(), 0);

    for (int it = 0; it < iterations; ++it) {
        for (int k = 0; k < minSample; ++k) {
            std::uniform_int_distribution<int> dist(k, static_cast<int>(corrs.size()) - 1);
            std::swap(indices[k], indices[dist(rng)]);
        }
        std::vector<std::pair<Star, Star>> sample;
        for (int k = 0; k < minSample; ++k) sample.push_back(corrs[indices[k]]);

        Homography H;
        bool ok = (model == AlignmentModel::AFFINE) ? fitAffine(sample, H) : fitHomographyDLT(sample, H);
        if (!ok) continue;

        std::vector<int> inliers;
        for (int i = 0; i < static_cast<int>(corrs.size()); ++i) {
            double px, py;
            H.apply(corrs[i].second.x, corrs[i].second.y, px, py);
            double err = std::hypot(px - corrs[i].first.x, py - corrs[i].first.y);
            if (err < inlierThresholdPx) inliers.push_back(i);
        }

        if (static_cast<int>(inliers.size()) > bestInliers) {
            bestInliers = static_cast<int>(inliers.size());
            bestInlierIndices = std::move(inliers);
            best = H;
            best.inliers = bestInliers;
        }
    }

    if (bestInliers < minSample) {
        best.valid = false;
        return best;
    }

    // Refine using all inliers (plus expand to full refStars/targetStars nearest neighbors)
    std::vector<std::pair<Star, Star>> refined;
    for (const auto& ts : targetStars) {
        double px, py;
        best.apply(ts.x, ts.y, px, py);
        double bestD = inlierThresholdPx;
        int bestR = -1;
        for (int r = 0; r < static_cast<int>(refStars.size()); ++r) {
            double d = std::hypot(px - refStars[r].x, py - refStars[r].y);
            if (d < bestD) {
                bestD = d;
                bestR = r;
            }
        }
        if (bestR >= 0) refined.push_back({refStars[bestR], ts});
    }

    if (static_cast<int>(refined.size()) >= minSample) {
        Homography finalH;
        bool ok = (model == AlignmentModel::AFFINE) ? fitAffine(refined, finalH) : fitHomographyDLT(refined, finalH);
        if (ok) {
            finalH.inliers = static_cast<int>(refined.size());
            return finalH;
        }
    }

    return best;
}

} // namespace darksky
