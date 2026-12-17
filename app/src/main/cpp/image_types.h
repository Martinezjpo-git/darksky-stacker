#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace darksky {

struct ImageF32 {
    int width = 0;
    int height = 0;
    // Interleaved linear RGB [0..1+], size = width * height * 3
    std::vector<float> rgb;

    bool empty() const { return width <= 0 || height <= 0 || rgb.empty(); }
    size_t pixelCount() const { return static_cast<size_t>(width) * static_cast<size_t>(height); }
};

struct Star {
    float x = 0.0f;
    float y = 0.0f;
    float flux = 0.0f;
    float peak = 0.0f;
    float fwhm = 2.5f;
    float eccentricity = 0.0f; // 0 = perfectly round, -> 1 = heavily trailed
    float angleRad = 0.0f;     // major axis orientation in radians
};

enum class RejectReason : int {
    OK = 0,
    TOO_FEW_STARS = 1,
    BLURRY = 2,
    TRAILED = 3,
    CLOUDY_OR_BRIGHT = 4,
    DECODE_ERROR = 5,
    ALIGN_FAILED = 6
};

struct FrameQuality {
    int starCount = 0;
    float medianFwhm = 0.0f;
    float medianEccentricity = 0.0f;
    float medianAngleRad = 0.0f;
    float skyBackground = 0.0f;
    float qualityScore = 0.0f; // 0..100
    RejectReason rejectReason = RejectReason::OK;
};

struct QualityThresholds {
    int minStars = 12;
    float maxFwhm = 7.5f;
    float maxEccentricity = 0.58f;
    float maxSkyBackground = 0.35f;
    float starDetectSigma = 5.0f;
};

struct Homography {
    // Maps target -> reference: [x', y', w']^T = H * [x, y, 1]^T
    double m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    int inliers = 0;
    bool valid = false;

    static Homography identity() {
        Homography h;
        h.valid = true;
        return h;
    }

    Homography inverse() const;
    void apply(double x, double y, double& ox, double& oy) const;
};

enum class StackMode : int {
    FREEZE_GROUND = 0,
    SKY_ONLY = 1,
    STAR_TRAILS = 2
};

enum class AlignmentModel : int {
    HOMOGRAPHY = 0,
    AFFINE = 1
};

struct EditParams {
    // Stretch & Tone
    float exposure = 0.0f;           // -3.0 .. +4.0 EV
    float blackPoint = 0.0f;         // 0.0 .. 0.30
    float asinhStretch = 12.0f;      // 0.0 .. 100.0 (Nebula/Galaxy haze stretch)
    float midtoneGamma = 1.0f;       // 0.35 .. 2.5
    float highlightProtect = 0.35f;  // 0.0 .. 1.0
    float contrast = 0.0f;           // -0.5 .. +0.8

    // Nebula & Star Detail
    float lightPollution = 0.65f;    // 0.0 .. 1.0
    float lpGridSmoothness = 0.5f;   // 0.0 .. 1.0
    float nebulaHazeBoost = 0.40f;   // 0.0 .. 1.0 (local midtone contrast)
    float deconvStrength = 0.35f;    // 0.0 .. 1.0 (star sharpening / trail tightening)
    float deconvRadius = 1.6f;       // 0.6 .. 4.5 px
    float deconvEllipticity = 0.0f;  // 0.0 .. 0.85 (0 = circular PSF, >0 = trail correction)
    float deconvAngleDeg = 0.0f;     // 0 .. 180 deg
    int deconvIterations = 6;        // 0 .. 15
    float starReduction = 0.15f;     // 0.0 .. 1.0

    // Color & Astro Noise
    bool autoNeutralizeBg = true;
    float temperature = 0.0f;        // -1.0 .. +1.0
    float tint = 0.0f;               // -1.0 .. +1.0
    float saturation = 1.15f;        // 0.0 .. 2.5
    float scnrGreen = 0.35f;         // 0.0 .. 1.0 (removes astro green cast)
    float chromaDenoise = 0.35f;     // 0.0 .. 1.0
    float lumaDenoise = 0.15f;       // 0.0 .. 1.0
};

} // namespace darksky
