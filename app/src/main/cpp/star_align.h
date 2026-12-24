#pragma once

#include "image_types.h"
#include <vector>

namespace darksky {

// Detects stars, measures each one at full frame resolution, and scores the frame.
// skyMask is optional (nullptr or empty = whole frame is sky).
void detectStarsAndQuality(
    const Frame& frame,
    const MaskMap* skyMask,
    const QualityThresholds& thresholds,
    std::vector<Star>& outStars,
    FrameQuality& outQuality
);

// Same measurement on a float linear image (the finished stack), used to auto-tune deconvolution.
void detectStarsAndQuality(
    const float* rgb, int width, int height,
    const MaskMap* skyMask,
    const QualityThresholds& thresholds,
    std::vector<Star>& outStars,
    FrameQuality& outQuality
);

// Aligns targetStars -> refStars: triangle voting for the initial match, RANSAC, then an iterated
// least-squares fit over every star. frameW/frameH bound the plausibility check on the result.
Homography alignStars(
    const std::vector<Star>& refStars,
    const std::vector<Star>& targetStars,
    AlignmentModel model,
    int frameW, int frameH
);

// Finds the horizon in a night frame. Returns a sky mask (255 = sky) and true when there is a clear
// ground region, or false when the frame looks like sky only.
bool detectSkyMask(const Frame& frame, int gridLongEdge, MaskMap& outMask);

} // namespace darksky
