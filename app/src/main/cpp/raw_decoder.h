#pragma once

#include "image_types.h"
#include <cstddef>
#include <cstdint>

namespace darksky {

// Decode a camera RAW (Sony ARW, DNG, CR2, NEF, etc.) from an in-memory buffer into linear RGB float32 [0..1].
// If halfSize is true, LibRaw performs fast 2x2 binning (great for 42MP -> 10.5MP fast mode).
bool decodeRawBuffer(const uint8_t* data, size_t size, bool halfSize, ImageF32& outImage, std::string& outError);

// Decode a fast downscaled preview (maxDim on longest edge) from a RAW buffer for thumbnails / sky mask painter.
bool decodeRawPreview(const uint8_t* data, size_t size, int maxDim, std::vector<uint32_t>& outArgb, int& outW, int& outH, std::string& outError);

} // namespace darksky
