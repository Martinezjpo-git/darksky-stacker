#pragma once

#include "image_types.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace darksky {

// White balance shared by every frame of a stack. Cameras on auto white balance change their multipliers
// from shot to shot, which would tint the stack and break dark subtraction, so the reference frame's wins.
struct WhiteBalance {
    float mul[4] = {0, 0, 0, 0};
    bool valid() const { return mul[0] > 0.0f && mul[1] > 0.0f && mul[2] > 0.0f; }
};

struct DecodeOptions {
    bool halfSize = true;
    WhiteBalance lockWb;           // used when valid(), otherwise the file's own
    bool forceLibRaw = false;      // skip the fast Bayer path (tests)
};

// Decodes a camera RAW from memory into linear sRGB-primary codes. Bayer sensors take a multi-threaded
// path straight from the sensor data; X-Trans, Foveon and other layouts go through LibRaw's own pipeline.
bool decodeRawBuffer(const uint8_t* data, size_t size, const DecodeOptions& opt, Frame& out, WhiteBalance& usedWb, std::string& err);

// Same, from an Android ParcelFileDescriptor via mmap (falls back to read for pipes).
bool decodeRawFd(int fd, const DecodeOptions& opt, Frame& out, WhiteBalance& usedWb, std::string& err);

// Camera-embedded JPEG, for instant thumbnails. False when there is none.
bool extractThumbnailFd(int fd, std::vector<uint8_t>& jpeg);

// Auto-stretches a small linear RGB image to ARGB so a dark night frame is easy to see.
void autoStretchArgb(const std::vector<float>& rgb, int w, int h, std::vector<uint32_t>& argb);

// Auto-stretched ARGB preview of a decoded frame, maxDim on its longest edge.
void renderFramePreview(const Frame& frame, int maxDim, std::vector<uint32_t>& argb, int& outW, int& outH);

} // namespace darksky
