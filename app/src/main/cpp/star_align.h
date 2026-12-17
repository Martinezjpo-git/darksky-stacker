#pragma once

#include "image_types.h"
#include <vector>

namespace darksky {

// Detect stars in an image (optionally restricted to skyMask where mask[i] > 0.5)
// and compute per-frame quality metrics (FWHM, trailing eccentricity, sky background, score).
void detectStarsAndQuality(
    const ImageF32& img,
    const std::vector<float>* skyMask, // optional, same dimensions as img or empty
    const QualityThresholds& thresholds,
    std::vector<Star>& outStars,
    FrameQuality& outQuality
);

// Align targetStars -> refStars using geometric triangle asterism hashing + RANSAC.
Homography alignStars(
    const std::vector<Star>& refStars,
    const std::vector<Star>& targetStars,
    AlignmentModel model,
    double inlierThresholdPx = 3.5
);

} // namespace darksky
