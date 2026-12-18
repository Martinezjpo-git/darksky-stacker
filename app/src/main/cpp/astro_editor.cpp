#include "astro_editor.h"
#include "parallel_pool.h"
#include "star_align.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numeric>

namespace darksky {

bool loadLinearImage(const std::string& path, ImageF32& outImg) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    int w = 0, h = 0;
    ifs.read(reinterpret_cast<char*>(&w), sizeof(int));
    ifs.read(reinterpret_cast<char*>(&h), sizeof(int));
    if (!ifs || w <= 0 || h <= 0 || w > 20000 || h > 20000) return false;
    outImg.width = w;
    outImg.height = h;
    const size_t n = static_cast<size_t>(w) * h * 3;
    outImg.rgb.resize(n);
    ifs.read(reinterpret_cast<char*>(outImg.rgb.data()), static_cast<std::streamsize>(n * sizeof(float)));
    return ifs.good();
}

void downscaleLinearImage(const ImageF32& src, int maxDim, ImageF32& dst) {
    if (src.empty()) return;
    int longest = std::max(src.width, src.height);
    if (longest <= maxDim || maxDim <= 0) {
        dst = src;
        return;
    }
    float scale = static_cast<float>(maxDim) / static_cast<float>(longest);
    dst.width = std::max(1, static_cast<int>(std::round(src.width * scale)));
    dst.height = std::max(1, static_cast<int>(std::round(src.height * scale)));
    dst.rgb.resize(static_cast<size_t>(dst.width) * dst.height * 3);

    int box = std::max(1, static_cast<int>(std::floor(1.0f / scale)));
    for (int y = 0; y < dst.height; ++y) {
        int sy0 = std::min(src.height - 1, static_cast<int>(y / scale));
        int sy1 = std::min(src.height, sy0 + box);
        for (int x = 0; x < dst.width; ++x) {
            int sx0 = std::min(src.width - 1, static_cast<int>(x / scale));
            int sx1 = std::min(src.width, sx0 + box);
            float r = 0, g = 0, b = 0;
            int cnt = 0;
            for (int sy = sy0; sy < sy1; ++sy) {
                for (int sx = sx0; sx < sx1; ++sx) {
                    size_t si = (static_cast<size_t>(sy) * src.width + sx) * 3;
                    r += src.rgb[si];
                    g += src.rgb[si + 1];
                    b += src.rgb[si + 2];
                    cnt++;
                }
            }
            float inv = 1.0f / std::max(1, cnt);
            size_t di = (static_cast<size_t>(y) * dst.width + x) * 3;
            dst.rgb[di] = r * inv;
            dst.rgb[di + 1] = g * inv;
            dst.rgb[di + 2] = b * inv;
        }
    }
}

static float percentileOf(std::vector<float>& v, float p) {
    if (v.empty()) return 0.0f;
    size_t idx = std::min(v.size() - 1, static_cast<size_t>(std::clamp(p, 0.0f, 1.0f) * (v.size() - 1)));
    std::nth_element(v.begin(), v.begin() + idx, v.end());
    return v[idx];
}

EditParams computeAutoEditParams(const ImageF32& linearImg, const std::vector<float>* skyMask) {
    EditParams p;
    if (linearImg.empty()) return p;

    const size_t px = linearImg.pixelCount();
    const bool useMask = (skyMask != nullptr && skyMask->size() == px);
    int step = std::max(1, static_cast<int>(px / 8000));

    std::vector<float> lums;
    lums.reserve(8000);
    for (size_t i = 0; i < px; i += step) {
        if (useMask && (*skyMask)[i] < 0.5f) continue;
        float l = 0.2126f * linearImg.rgb[i * 3] + 0.7152f * linearImg.rgb[i * 3 + 1] + 0.0722f * linearImg.rgb[i * 3 + 2];
        lums.push_back(l);
    }

    if (!lums.empty()) {
        float med = percentileOf(lums, 0.50f);
        float p15 = percentileOf(lums, 0.15f);
        float p95 = percentileOf(lums, 0.95f);

        // Set black point just below sky floor so faint nebula haze is preserved
        p.blackPoint = std::clamp(p15 * 0.85f, 0.0f, 0.25f);

        // Choose Asinh stretch inversely proportional to linear midtone brightness
        float dyn = std::max(0.004f, p95 - p15);
        float targetStretch = std::clamp(1.2f / dyn, 6.0f, 65.0f);
        p.asinhStretch = targetStretch;
        p.exposure = (med < 0.02f) ? 0.6f : 0.15f;
        p.lightPollution = (med > 0.04f) ? 0.75f : 0.45f;
        p.nebulaHazeBoost = 0.45f;
    }

    // Estimate star PSF automatically from the stacked image so deconvolution targets actual blur/trailing
    std::vector<Star> stars;
    FrameQuality q;
    QualityThresholds qt;
    detectStarsAndQuality(linearImg, skyMask, qt, stars, q);
    if (q.starCount >= 6) {
        // Convert FWHM to Gaussian sigma radius for preview/full scale
        float sigmaPx = std::clamp(q.medianFwhm / 2.35482f, 0.8f, 3.8f);
        p.deconvRadius = sigmaPx;
        p.deconvEllipticity = (q.medianEccentricity > 0.25f) ? std::clamp(q.medianEccentricity, 0.0f, 0.78f) : 0.0f;
        float deg = q.medianAngleRad * 180.0f / 3.14159265f;
        if (deg < 0.0f) deg += 180.0f;
        p.deconvAngleDeg = deg;
        p.deconvStrength = (q.medianFwhm > 3.2f || q.medianEccentricity > 0.30f) ? 0.55f : 0.25f;
        p.deconvIterations = (p.deconvStrength > 0.4f) ? 8 : 5;
    }

    return p;
}

// Fast separable Gaussian blur on a single-channel float image
static void gaussianBlur1D(const std::vector<float>& src, std::vector<float>& dst, int w, int h, float sigma) {
    if (sigma <= 0.25f) {
        dst = src;
        return;
    }
    int rad = std::clamp(static_cast<int>(std::ceil(sigma * 2.5f)), 1, 24);
    std::vector<float> k(2 * rad + 1);
    float sum = 0.0f;
    float inv2s2 = 1.0f / (2.0f * sigma * sigma);
    for (int i = -rad; i <= rad; ++i) {
        k[i + rad] = std::exp(-i * i * inv2s2);
        sum += k[i + rad];
    }
    for (float& v : k) v /= sum;

    std::vector<float> tmp(static_cast<size_t>(w) * h, 0.0f);
    dst.assign(static_cast<size_t>(w) * h, 0.0f);

    parallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            size_t row = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                float acc = 0.0f;
                for (int i = -rad; i <= rad; ++i) {
                    int sx = std::clamp(x + i, 0, w - 1);
                    acc += src[row + sx] * k[i + rad];
                }
                tmp[row + x] = acc;
            }
        }
    });
    parallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            size_t row = static_cast<size_t>(y) * w;
            for (int x = 0; x < w; ++x) {
                float acc = 0.0f;
                for (int i = -rad; i <= rad; ++i) {
                    int sy = std::clamp(y + i, 0, h - 1);
                    acc += tmp[static_cast<size_t>(sy) * w + x] * k[i + rad];
                }
                dst[row + x] = acc;
            }
        }
    });
}

// 2D convolution with small oriented PSF kernel (parallelized across 6 cores for fast RL deconvolution)
static void convolve2D(
    const std::vector<float>& src,
    std::vector<float>& dst,
    int w, int h,
    const std::vector<float>& kernel,
    int kRad
) {
    int kSize = 2 * kRad + 1;
    dst.assign(static_cast<size_t>(w) * h, 0.0f);
    parallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                float acc = 0.0f;
                for (int ky = -kRad; ky <= kRad; ++ky) {
                    int sy = std::clamp(y + ky, 0, h - 1);
                    const float* sRow = &src[static_cast<size_t>(sy) * w];
                    const float* kRow = &kernel[(ky + kRad) * kSize];
                    for (int kx = -kRad; kx <= kRad; ++kx) {
                        int sx = std::clamp(x + kx, 0, w - 1);
                        acc += sRow[sx] * kRow[kx + kRad];
                    }
                }
                dst[static_cast<size_t>(y) * w + x] = acc;
            }
        }
    });
}

static void applyLightPollutionRemoval(ImageF32& img, const std::vector<float>* skyMask, float strength, float smoothness) {
    if (strength <= 0.01f) return;
    int gx = 10, gy = 8;
    int cellW = std::max(1, img.width / gx);
    int cellH = std::max(1, img.height / gy);
    const bool useMask = (skyMask != nullptr && skyMask->size() == img.pixelCount());

    std::vector<float> gridR(gx * gy, 0.0f), gridG(gx * gy, 0.0f), gridB(gx * gy, 0.0f);
    std::vector<float> valsR, valsG, valsB;

    for (int cy = 0; cy < gy; ++cy) {
        int y0 = cy * cellH;
        int y1 = (cy == gy - 1) ? img.height : (y0 + cellH);
        for (int cx = 0; cx < gx; ++cx) {
            int x0 = cx * cellW;
            int x1 = (cx == gx - 1) ? img.width : (x0 + cellW);
            valsR.clear(); valsG.clear(); valsB.clear();
            int step = std::max(1, ((x1 - x0) * (y1 - y0)) / 300);
            int k = 0;
            for (int y = y0; y < y1; y += 2) {
                for (int x = x0; x < x1; x += 2) {
                    if ((k++ % step) != 0) continue;
                    size_t i = static_cast<size_t>(y) * img.width + x;
                    if (useMask && (*skyMask)[i] < 0.5f) continue;
                    valsR.push_back(img.rgb[i * 3]);
                    valsG.push_back(img.rgb[i * 3 + 1]);
                    valsB.push_back(img.rgb[i * 3 + 2]);
                }
            }
            int gIdx = cy * gx + cx;
            if (!valsR.empty()) {
                gridR[gIdx] = percentileOf(valsR, 0.18f);
                gridG[gIdx] = percentileOf(valsG, 0.18f);
                gridB[gIdx] = percentileOf(valsB, 0.18f);
            }
        }
    }

    // Smooth coarse grid based on lpGridSmoothness
    int passes = 1 + static_cast<int>(std::round(smoothness * 4.0f));
    auto smoothGrid = [&](std::vector<float>& g) {
        std::vector<float> tmp = g;
        for (int p = 0; p < passes; ++p) {
            for (int y = 0; y < gy; ++y) {
                for (int x = 0; x < gx; ++x) {
                    float sum = 0, w = 0;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            int nx = std::clamp(x + dx, 0, gx - 1);
                            int ny = std::clamp(y + dy, 0, gy - 1);
                            float wt = (dx == 0 && dy == 0) ? 4.0f : 1.0f;
                            sum += g[ny * gx + nx] * wt;
                            w += wt;
                        }
                    }
                    tmp[y * gx + x] = sum / w;
                }
            }
            g.swap(tmp);
        }
    };
    smoothGrid(gridR);
    smoothGrid(gridG);
    smoothGrid(gridB);

    // Preserve a small dark-sky floor (min grid value) so we remove gradients without clipping dark sky to pure 0
    float minR = *std::min_element(gridR.begin(), gridR.end()) * 0.2f;
    float minG = *std::min_element(gridG.begin(), gridG.end()) * 0.2f;
    float minB = *std::min_element(gridB.begin(), gridB.end()) * 0.2f;

    parallelForRows(img.height, [&](int y0Row, int y1Row) {
        for (int y = y0Row; y < y1Row; ++y) {
            float fy = (static_cast<float>(y) + 0.5f) / img.height * (gy - 1);
            int y0 = std::clamp(static_cast<int>(fy), 0, gy - 1);
            int y1 = std::min(y0 + 1, gy - 1);
            float ty = fy - y0;
            for (int x = 0; x < img.width; ++x) {
                float fx = (static_cast<float>(x) + 0.5f) / img.width * (gx - 1);
                int x0 = std::clamp(static_cast<int>(fx), 0, gx - 1);
                int x1 = std::min(x0 + 1, gx - 1);
                float tx = fx - x0;

                auto sampleG = [&](const std::vector<float>& g) {
                    return g[y0 * gx + x0] * (1 - tx) * (1 - ty)
                         + g[y0 * gx + x1] * tx * (1 - ty)
                         + g[y1 * gx + x0] * (1 - tx) * ty
                         + g[y1 * gx + x1] * tx * ty;
                };

                size_t i = static_cast<size_t>(y) * img.width + x;
                float maskW = useMask ? (*skyMask)[i] : 1.0f;
                float s = strength * maskW;
                img.rgb[i * 3]     = std::max(0.0f, img.rgb[i * 3]     - s * std::max(0.0f, sampleG(gridR) - minR));
                img.rgb[i * 3 + 1] = std::max(0.0f, img.rgb[i * 3 + 1] - s * std::max(0.0f, sampleG(gridG) - minG));
                img.rgb[i * 3 + 2] = std::max(0.0f, img.rgb[i * 3 + 2] - s * std::max(0.0f, sampleG(gridB) - minB));
            }
        }
    });
}

static void applyStarDeconvolution(ImageF32& img, const EditParams& params) {
    if (params.deconvStrength <= 0.01f || params.deconvIterations <= 0) return;

    int w = img.width, h = img.height;
    size_t px = img.pixelCount();

    // Build oriented elliptical Gaussian PSF kernel (handles both round softness & elongated star trails)
    float sigmaMajor = std::clamp(params.deconvRadius, 0.6f, 4.0f);
    float ellip = std::clamp(params.deconvEllipticity, 0.0f, 0.85f);
    float sigmaMinor = std::max(0.55f, sigmaMajor * std::sqrt(1.0f - ellip * ellip));
    float theta = params.deconvAngleDeg * 3.14159265f / 180.0f;
    float cosT = std::cos(theta), sinT = std::sin(theta);

    int kRad = std::clamp(static_cast<int>(std::ceil(sigmaMajor * 2.2f)), 1, 5);
    int kSize = 2 * kRad + 1;
    std::vector<float> psf(kSize * kSize, 0.0f);
    float kSum = 0.0f;
    for (int ky = -kRad; ky <= kRad; ++ky) {
        for (int kx = -kRad; kx <= kRad; ++kx) {
            float xr = kx * cosT + ky * sinT;
            float yr = -kx * sinT + ky * cosT;
            float val = std::exp(-0.5f * ((xr * xr) / (sigmaMajor * sigmaMajor) + (yr * yr) / (sigmaMinor * sigmaMinor)));
            psf[(ky + kRad) * kSize + (kx + kRad)] = val;
            kSum += val;
        }
    }
    for (float& v : psf) v /= std::max(kSum, 1e-6f);

    // Flipped PSF (for symmetric elliptical Gaussian it's identical, kept explicit for generality)
    std::vector<float> psfFlip(psf.rbegin(), psf.rend());

    // Extract luminance
    std::vector<float> lum(px);
    for (size_t i = 0; i < px; ++i) {
        lum[i] = std::max(1e-5f, 0.2126f * img.rgb[i * 3] + 0.7152f * img.rgb[i * 3 + 1] + 0.0722f * img.rgb[i * 3 + 2]);
    }

    // Estimate background floor so RL deconvolution doesn't amplify background read noise
    std::vector<float> sampleL;
    sampleL.reserve(4000);
    int step = std::max(1, static_cast<int>(px / 4000));
    for (size_t i = 0; i < px; i += step) sampleL.push_back(lum[i]);
    float bgFloor = percentileOf(sampleL, 0.50f);
    float regEps = std::max(0.002f, bgFloor * 0.5f);

    std::vector<float> est = lum;
    std::vector<float> conv, ratio(px), corr;

    int iters = std::clamp(params.deconvIterations, 1, 12);
    for (int it = 0; it < iters; ++it) {
        convolve2D(est, conv, w, h, psf, kRad);
        for (size_t i = 0; i < px; ++i) {
            // Damped ratio prevents ringing in dark sky around bright stars
            float r = (lum[i] + regEps) / (conv[i] + regEps);
            ratio[i] = std::clamp(r, 0.4f, 2.5f);
        }
        convolve2D(ratio, corr, w, h, psfFlip, kRad);
        for (size_t i = 0; i < px; ++i) {
            est[i] = std::max(0.0f, est[i] * corr[i]);
        }
    }

    // Blend sharpened luminance back proportionally into RGB (preserving true star colors)
    float s = std::clamp(params.deconvStrength, 0.0f, 1.0f);
    for (size_t i = 0; i < px; ++i) {
        // Gate gently above background so sky noise stays smooth
        float starGate = std::clamp((lum[i] - bgFloor * 1.15f) / std::max(0.01f, bgFloor * 2.0f), 0.0f, 1.0f);
        float targetLum = lum[i] + (est[i] - lum[i]) * s * starGate;
        float scale = std::clamp(targetLum / lum[i], 0.5f, 3.0f);
        img.rgb[i * 3]     *= scale;
        img.rgb[i * 3 + 1] *= scale;
        img.rgb[i * 3 + 2] *= scale;
    }
}

static void applyStarReduction(ImageF32& img, float strength) {
    if (strength <= 0.01f) return;
    int w = img.width, h = img.height;
    size_t px = img.pixelCount();
    std::vector<float> lum(px);
    for (size_t i = 0; i < px; ++i) {
        lum[i] = 0.2126f * img.rgb[i * 3] + 0.7152f * img.rgb[i * 3 + 1] + 0.0722f * img.rgb[i * 3 + 2];
    }

    // 3x3 local minimum & local mean to detect compact star peaks vs smooth nebula haze
    std::vector<float> eroded = lum;
    for (int y = 1; y < h - 1; ++y) {
        for (int x = 1; x < w - 1; ++x) {
            size_t idx = static_cast<size_t>(y) * w + x;
            float mn = lum[idx];
            float avg = 0.0f;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    float v = lum[static_cast<size_t>(y + dy) * w + (x + dx)];
                    mn = std::min(mn, v);
                    avg += v;
                }
            }
            avg /= 9.0f;
            // Only shrink sharp star-like peaks (brighter than local neighborhood), leave broad nebulae untouched
            float peakness = std::clamp((lum[idx] - avg) * 6.0f, 0.0f, 1.0f);
            eroded[idx] = lum[idx] * (1.0f - strength * 0.55f * peakness) + mn * (strength * 0.55f * peakness);
        }
    }

    for (size_t i = 0; i < px; ++i) {
        if (lum[i] > 1e-5f) {
            float scale = eroded[i] / lum[i];
            img.rgb[i * 3]     *= scale;
            img.rgb[i * 3 + 1] *= scale;
            img.rgb[i * 3 + 2] *= scale;
        }
    }
}

void applyAstroEditPipeline(
    const ImageF32& linearImg,
    const std::vector<float>* skyMask,
    const EditParams& params,
    ImageF32& outDisplayRgb
) {
    if (linearImg.empty()) return;
    outDisplayRgb = linearImg;
    const size_t px = outDisplayRgb.pixelCount();

    // 1. Light Pollution Gradient Removal (linear domain)
    applyLightPollutionRemoval(outDisplayRgb, skyMask, params.lightPollution, params.lpGridSmoothness);

    // 2. PSF Star Deconvolution (linear domain, tightens soft or mildly trailed stars)
    applyStarDeconvolution(outDisplayRgb, params);

    // 3. Auto Background Neutralization (aligns R/G/B sky floor to clean neutral dark charcoal)
    if (params.autoNeutralizeBg) {
        std::vector<float> sR, sG, sB;
        int step = std::max(1, static_cast<int>(px / 6000));
        for (size_t i = 0; i < px; i += step) {
            sR.push_back(outDisplayRgb.rgb[i * 3]);
            sG.push_back(outDisplayRgb.rgb[i * 3 + 1]);
            sB.push_back(outDisplayRgb.rgb[i * 3 + 2]);
        }
        float bR = percentileOf(sR, 0.15f);
        float bG = percentileOf(sG, 0.15f);
        float bB = percentileOf(sB, 0.15f);
        float targetB = std::min({bR, bG, bB});
        for (size_t i = 0; i < px; ++i) {
            outDisplayRgb.rgb[i * 3]     = std::max(0.0f, outDisplayRgb.rgb[i * 3]     - (bR - targetB));
            outDisplayRgb.rgb[i * 3 + 1] = std::max(0.0f, outDisplayRgb.rgb[i * 3 + 1] - (bG - targetB));
            outDisplayRgb.rgb[i * 3 + 2] = std::max(0.0f, outDisplayRgb.rgb[i * 3 + 2] - (bB - targetB));
        }
    }

    // 4. White Balance + Exposure + Black Point + Color-Preserving Asinh Nebula Stretch
    float expGain = std::pow(2.0f, params.exposure);
    float wbR = 1.0f + params.temperature * 0.35f;
    float wbG = 1.0f - params.tint * 0.25f;
    float wbB = 1.0f - params.temperature * 0.35f;
    float bp = std::clamp(params.blackPoint, 0.0f, 0.4f);
    float asinhS = std::max(0.001f, params.asinhStretch);
    float invAsinhNorm = 1.0f / std::asinh(asinhS);
    float invGamma = 1.0f / std::clamp(params.midtoneGamma, 0.25f, 3.0f);

    parallelForRows(outDisplayRgb.height, [&](int y0, int y1) {
        size_t pBegin = static_cast<size_t>(y0) * outDisplayRgb.width;
        size_t pEnd = static_cast<size_t>(y1) * outDisplayRgb.width;
        for (size_t i = pBegin; i < pEnd; ++i) {
            size_t c = i * 3;
            float r = std::max(0.0f, (outDisplayRgb.rgb[c]     * wbR - bp) * expGain);
            float g = std::max(0.0f, (outDisplayRgb.rgb[c + 1] * wbG - bp) * expGain);
            float b = std::max(0.0f, (outDisplayRgb.rgb[c + 2] * wbB - bp) * expGain);

            if (params.scnrGreen > 0.001f) {
                float avgRB = 0.5f * (r + b);
                if (g > avgRB) {
                    g = g * (1.0f - params.scnrGreen) + avgRB * params.scnrGreen;
                }
            }

            float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            if (lum > 1e-7f) {
                float stretchedLum = (params.asinhStretch > 0.05f)
                    ? (std::asinh(lum * asinhS) * invAsinhNorm)
                    : lum;
                if (params.highlightProtect > 0.01f) {
                    float hp = params.highlightProtect;
                    stretchedLum = stretchedLum / (1.0f + hp * stretchedLum) * (1.0f + hp);
                }
                stretchedLum = std::pow(std::clamp(stretchedLum, 0.0f, 1.0f), invGamma);
                float scale = stretchedLum / lum;
                r *= scale;
                g *= scale;
                b *= scale;
            }

            float maxC = std::max({r, g, b, 1.0f});
            if (maxC > 1.0f) {
                r /= maxC; g /= maxC; b /= maxC;
            }

            outDisplayRgb.rgb[c]     = std::clamp(r, 0.0f, 1.0f);
            outDisplayRgb.rgb[c + 1] = std::clamp(g, 0.0f, 1.0f);
            outDisplayRgb.rgb[c + 2] = std::clamp(b, 0.0f, 1.0f);
        }
    });

    // 5. Star Reduction (non-linear domain, helps faint nebulae stand out)
    applyStarReduction(outDisplayRgb, params.starReduction);

    // 6. Faint Nebula / Galaxy Local Contrast Boost (multi-scale midtone lift)
    if (params.nebulaHazeBoost > 0.01f) {
        std::vector<float> lum(px), blurred;
        for (size_t i = 0; i < px; ++i) {
            lum[i] = 0.2126f * outDisplayRgb.rgb[i * 3] + 0.7152f * outDisplayRgb.rgb[i * 3 + 1] + 0.0722f * outDisplayRgb.rgb[i * 3 + 2];
        }
        float radius = std::clamp(std::max(outDisplayRgb.width, outDisplayRgb.height) * 0.012f, 4.0f, 18.0f);
        gaussianBlur1D(lum, blurred, outDisplayRgb.width, outDisplayRgb.height, radius);
        float boost = params.nebulaHazeBoost * 0.95f;
        for (size_t i = 0; i < px; ++i) {
            // Focus boost on faint-to-midtone nebulae (0.04 .. 0.65), leaving clipped stars alone
            float midWeight = std::clamp(lum[i] * 5.0f, 0.0f, 1.0f) * std::clamp((0.85f - lum[i]) * 2.5f, 0.0f, 1.0f);
            float detail = lum[i] - blurred[i];
            float newLum = std::clamp(lum[i] + detail * boost * midWeight, 0.0f, 1.0f);
            if (lum[i] > 1e-5f) {
                float sc = newLum / lum[i];
                outDisplayRgb.rgb[i * 3]     = std::clamp(outDisplayRgb.rgb[i * 3]     * sc, 0.0f, 1.0f);
                outDisplayRgb.rgb[i * 3 + 1] = std::clamp(outDisplayRgb.rgb[i * 3 + 1] * sc, 0.0f, 1.0f);
                outDisplayRgb.rgb[i * 3 + 2] = std::clamp(outDisplayRgb.rgb[i * 3 + 2] * sc, 0.0f, 1.0f);
            }
        }
    }

    // 7. Chroma & Luminance Noise Reduction
    if (params.chromaDenoise > 0.01f || params.lumaDenoise > 0.01f) {
        std::vector<float> Y(px), Cb(px), Cr(px), Yb, Cbb, Crb;
        for (size_t i = 0; i < px; ++i) {
            float r = outDisplayRgb.rgb[i * 3];
            float g = outDisplayRgb.rgb[i * 3 + 1];
            float b = outDisplayRgb.rgb[i * 3 + 2];
            Y[i]  =  0.299f * r + 0.587f * g + 0.114f * b;
            Cb[i] = -0.168736f * r - 0.331264f * g + 0.5f * b;
            Cr[i] =  0.5f * r - 0.418688f * g - 0.081312f * b;
        }
        if (params.chromaDenoise > 0.01f) {
            gaussianBlur1D(Cb, Cbb, outDisplayRgb.width, outDisplayRgb.height, 1.0f + params.chromaDenoise * 3.0f);
            gaussianBlur1D(Cr, Crb, outDisplayRgb.width, outDisplayRgb.height, 1.0f + params.chromaDenoise * 3.0f);
        }
        if (params.lumaDenoise > 0.01f) {
            gaussianBlur1D(Y, Yb, outDisplayRgb.width, outDisplayRgb.height, 0.8f + params.lumaDenoise * 1.4f);
        }
        for (size_t i = 0; i < px; ++i) {
            float yv = Y[i];
            if (params.lumaDenoise > 0.01f) {
                // Edge-preserving: only smooth low-contrast shadow/sky noise, keep stars sharp
                float diff = std::abs(Y[i] - Yb[i]);
                float edgeMask = std::exp(-(diff * diff) / 0.0025f);
                yv = Y[i] * (1.0f - params.lumaDenoise * 0.7f * edgeMask) + Yb[i] * (params.lumaDenoise * 0.7f * edgeMask);
            }
            float cb = (params.chromaDenoise > 0.01f) ? (Cb[i] * (1.0f - params.chromaDenoise) + Cbb[i] * params.chromaDenoise) : Cb[i];
            float cr = (params.chromaDenoise > 0.01f) ? (Cr[i] * (1.0f - params.chromaDenoise) + Crb[i] * params.chromaDenoise) : Cr[i];
            outDisplayRgb.rgb[i * 3]     = std::clamp(yv + 1.402f * cr, 0.0f, 1.0f);
            outDisplayRgb.rgb[i * 3 + 1] = std::clamp(yv - 0.344136f * cb - 0.714136f * cr, 0.0f, 1.0f);
            outDisplayRgb.rgb[i * 3 + 2] = std::clamp(yv + 1.772f * cb, 0.0f, 1.0f);
        }
    }

    // 8. Final Contrast, Saturation & sRGB Gamma encoding
    float cFactor = 1.0f + params.contrast;
    float sat = std::clamp(params.saturation, 0.0f, 2.5f);
    parallelForRows(outDisplayRgb.height, [&](int y0, int y1) {
        size_t pBegin = static_cast<size_t>(y0) * outDisplayRgb.width;
        size_t pEnd = static_cast<size_t>(y1) * outDisplayRgb.width;
        for (size_t i = pBegin; i < pEnd; ++i) {
            size_t c = i * 3;
            float r = std::clamp((outDisplayRgb.rgb[c]     - 0.5f) * cFactor + 0.5f, 0.0f, 1.0f);
            float g = std::clamp((outDisplayRgb.rgb[c + 1] - 0.5f) * cFactor + 0.5f, 0.0f, 1.0f);
            float b = std::clamp((outDisplayRgb.rgb[c + 2] - 0.5f) * cFactor + 0.5f, 0.0f, 1.0f);

            float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            r = std::clamp(lum + (r - lum) * sat, 0.0f, 1.0f);
            g = std::clamp(lum + (g - lum) * sat, 0.0f, 1.0f);
            b = std::clamp(lum + (b - lum) * sat, 0.0f, 1.0f);

            auto toSrgb = [](float v) {
                return (v <= 0.0031308f) ? (12.92f * v) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
            };
            outDisplayRgb.rgb[c]     = std::clamp(toSrgb(r), 0.0f, 1.0f);
            outDisplayRgb.rgb[c + 1] = std::clamp(toSrgb(g), 0.0f, 1.0f);
            outDisplayRgb.rgb[c + 2] = std::clamp(toSrgb(b), 0.0f, 1.0f);
        }
    });
}

void displayRgbToArgb8888(const ImageF32& displayImg, std::vector<uint32_t>& outArgb) {
    size_t px = displayImg.pixelCount();
    outArgb.resize(px);
    parallelForRows(displayImg.height, [&](int y0, int y1) {
        size_t pBegin = static_cast<size_t>(y0) * displayImg.width;
        size_t pEnd = static_cast<size_t>(y1) * displayImg.width;
        for (size_t i = pBegin; i < pEnd; ++i) {
            uint32_t r = static_cast<uint32_t>(std::clamp(displayImg.rgb[i * 3]     * 255.0f, 0.0f, 255.0f));
            uint32_t g = static_cast<uint32_t>(std::clamp(displayImg.rgb[i * 3 + 1] * 255.0f, 0.0f, 255.0f));
            uint32_t b = static_cast<uint32_t>(std::clamp(displayImg.rgb[i * 3 + 2] * 255.0f, 0.0f, 255.0f));
            outArgb[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    });
}

void computeHistogram(const ImageF32& displayImg, std::vector<int32_t>& outHist1024) {
    outHist1024.assign(1024, 0);
    size_t px = displayImg.pixelCount();
    for (size_t i = 0; i < px; ++i) {
        int r = std::clamp(static_cast<int>(displayImg.rgb[i * 3]     * 255.0f), 0, 255);
        int g = std::clamp(static_cast<int>(displayImg.rgb[i * 3 + 1] * 255.0f), 0, 255);
        int b = std::clamp(static_cast<int>(displayImg.rgb[i * 3 + 2] * 255.0f), 0, 255);
        int l = std::clamp(static_cast<int>((0.2126f * r + 0.7152f * g + 0.0722f * b)), 0, 255);
        outHist1024[r]++;
        outHist1024[256 + g]++;
        outHist1024[512 + b]++;
        outHist1024[768 + l]++;
    }
}

bool writeTiff16(const std::string& path, const ImageF32& displayImg) {
    if (displayImg.empty()) return false;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;

    uint32_t w = static_cast<uint32_t>(displayImg.width);
    uint32_t h = static_cast<uint32_t>(displayImg.height);
    uint32_t imageBytes = w * h * 3 * 2;

    auto writeU16 = [&](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
    auto writeU32 = [&](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
    auto writeIfd = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
        writeU16(tag); writeU16(type); writeU32(count); writeU32(val);
    };

    // Little-endian TIFF header
    ofs.write("II", 2);
    writeU16(42);
    writeU32(8); // IFD offset

    constexpr uint16_t numEntries = 11;
    uint32_t extraOffset = 8 + 2 + numEntries * 12 + 4; // BitsPerSample (6 bytes)
    uint32_t pixelOffset = extraOffset + 6;

    writeU16(numEntries);
    writeIfd(256, 4, 1, w);             // ImageWidth
    writeIfd(257, 4, 1, h);             // ImageLength
    writeIfd(258, 3, 3, extraOffset);   // BitsPerSample -> [16, 16, 16]
    writeIfd(259, 3, 1, 1);             // Compression = None
    writeIfd(262, 3, 1, 2);             // PhotometricInterpretation = RGB
    writeIfd(273, 4, 1, pixelOffset);   // StripOffsets
    writeIfd(277, 3, 1, 3);             // SamplesPerPixel = 3
    writeIfd(278, 4, 1, h);             // RowsPerStrip
    writeIfd(279, 4, 1, imageBytes);    // StripByteCounts
    writeIfd(284, 3, 1, 1);             // PlanarConfiguration = Chunky
    writeIfd(339, 3, 1, 1);             // SampleFormat = Unsigned Int
    writeU32(0); // Next IFD = none

    // BitsPerSample array
    writeU16(16); writeU16(16); writeU16(16);

    // Write 16-bit RGB pixels row by row
    std::vector<uint16_t> rowBuf(w * 3);
    for (uint32_t y = 0; y < h; ++y) {
        size_t base = static_cast<size_t>(y) * w * 3;
        for (uint32_t i = 0; i < w * 3; ++i) {
            rowBuf[i] = static_cast<uint16_t>(std::clamp(displayImg.rgb[base + i] * 65535.0f, 0.0f, 65535.0f));
        }
        ofs.write(reinterpret_cast<const char*>(rowBuf.data()), static_cast<std::streamsize>(w * 3 * sizeof(uint16_t)));
    }
    return ofs.good();
}

} // namespace darksky
