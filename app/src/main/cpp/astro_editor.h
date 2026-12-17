#pragma once

#include "image_types.h"
#include <cstdint>
#include <string>
#include <vector>

namespace darksky {

// Load saved linear stacked image from workDir/stacked_linear.bin
bool loadLinearImage(const std::string& path, ImageF32& outImg);

// Downscale a linear ImageF32 to maxDim on longest edge for responsive interactive editing preview
void downscaleLinearImage(const ImageF32& src, int maxDim, ImageF32& dst);

// Automatically compute optimal Dark Sky editing parameters (black point, Asinh nebula stretch,
// light pollution removal, and PSF star deconvolution parameters from detected star sharpness/trailing).
EditParams computeAutoEditParams(const ImageF32& linearImg, const std::vector<float>* skyMask);

// Apply the full non-destructive Dark Sky Editing Suite pipeline to a linear image.
// Output is display-ready RGB float32 in [0..1] (sRGB encoded).
void applyAstroEditPipeline(
    const ImageF32& linearImg,
    const std::vector<float>* skyMask,
    const EditParams& params,
    ImageF32& outDisplayRgb
);

// Convert display-ready RGB float32 [0..1] to Android ARGB_8888 uint32_t pixels.
void displayRgbToArgb8888(const ImageF32& displayImg, std::vector<uint32_t>& outArgb);

// Compute a 256-bin RGB+Luma histogram (4 * 256 = 1024 ints) for the Editing Suite UI.
void computeHistogram(const ImageF32& displayImg, std::vector<int32_t>& outHist1024);

// Write a 16-bit uncompressed RGB TIFF file directly to disk (ideal for Lightroom Mobile / Photoshop).
bool writeTiff16(const std::string& path, const ImageF32& displayImg);

} // namespace darksky
