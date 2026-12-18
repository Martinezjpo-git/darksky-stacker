#pragma once

#include "image_types.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace darksky {

// Decode a camera RAW (Sony ARW, Nikon Zf NEF, Canon CR3, DNG, Fuji RAF, Olympus ORF, etc.)
// from an in-memory buffer into linear RGB float32 [0..1].
bool decodeRawBuffer(const uint8_t* data, size_t size, bool halfSize, ImageF32& outImage, std::string& outError);

// Zero-copy RAW decode directly from an Android ParcelFileDescriptor via mmap (falls back to read).
// Eliminates JVM ByteArray allocation & memcpy overhead on 42MP+ RAW files.
bool decodeRawFd(int fd, bool halfSize, ImageF32& outImage, std::string& outError);

// Decode a fast downscaled preview (maxDim on longest edge) from a RAW buffer or FD.
bool decodeRawPreview(const uint8_t* data, size_t size, int maxDim, std::vector<uint32_t>& outArgb, int& outW, int& outH, std::string& outError);
bool decodeRawPreviewFd(int fd, int maxDim, std::vector<uint32_t>& outArgb, int& outW, int& outH, std::string& outError);

} // namespace darksky
