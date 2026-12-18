#include "raw_decoder.h"
#include "parallel_pool.h"

#include "third_party/LibRaw/libraw/libraw.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace darksky {

bool decodeRawBuffer(const uint8_t* data, size_t size, bool halfSize, ImageF32& outImage, std::string& outError) {
    if (!data || size == 0) {
        outError = "Empty input buffer";
        return false;
    }

    auto raw = std::make_unique<LibRaw>();
    int ret = raw->open_buffer(const_cast<uint8_t*>(data), size);
    if (ret != LIBRAW_SUCCESS) {
        outError = std::string("LibRaw open_buffer failed: ") + libraw_strerror(ret);
        return false;
    }

    ret = raw->unpack();
    if (ret != LIBRAW_SUCCESS) {
        outError = std::string("LibRaw unpack failed: ") + libraw_strerror(ret);
        return false;
    }

    // Configure for fast, crisp linear 16-bit astrophotography output
    auto& p = raw->imgdata.params;
    p.output_bps = 16;
    p.output_color = 1;      // sRGB linear primaries
    p.gamm[0] = 1.0;         // Strictly linear gamma (essential for accurate stacking & deconvolution)
    p.gamm[1] = 1.0;
    p.no_auto_bright = 1;    // Keep consistent brightness across all stacked frames
    p.use_camera_wb = 1;     // Preserve camera white balance
    p.half_size = halfSize ? 1 : 0; // Fast 2x2 bin when enabled
    // PPG (2) is 2-3x faster than AHD (3) while keeping pinpoint stars sharp across Sony/Nikon/Canon sensors
    p.user_qual = halfSize ? 0 : 2;
    p.highlight = 0;

    ret = raw->dcraw_process();
    if (ret != LIBRAW_SUCCESS) {
        outError = std::string("LibRaw dcraw_process failed: ") + libraw_strerror(ret);
        return false;
    }

    int errCode = 0;
    libraw_processed_image_t* img = raw->dcraw_make_mem_image(&errCode);
    if (!img || errCode != LIBRAW_SUCCESS) {
        outError = std::string("LibRaw dcraw_make_mem_image failed: ") + libraw_strerror(errCode);
        if (img) LibRaw::dcraw_clear_mem(img);
        return false;
    }

    if (img->type != LIBRAW_IMAGE_BITMAP || img->colors != 3 || img->bits != 16) {
        outError = "Unexpected LibRaw output format";
        LibRaw::dcraw_clear_mem(img);
        return false;
    }

    outImage.width = img->width;
    outImage.height = img->height;
    const size_t n = static_cast<size_t>(img->width) * static_cast<size_t>(img->height) * 3;
    outImage.rgb.resize(n);

    const uint16_t* src = reinterpret_cast<const uint16_t*>(img->data);
    float* dst = outImage.rgb.data();
    constexpr float inv65535 = 1.0f / 65535.0f;

    // Parallel 16-bit -> float32 conversion across 6 performance cores (auto-vectorized by Clang NEON)
    int h = img->height;
    int rowFloats = img->width * 3;
    parallelForRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            size_t base = static_cast<size_t>(y) * rowFloats;
            const uint16_t* s = src + base;
            float* d = dst + base;
            for (int i = 0; i < rowFloats; ++i) {
                d[i] = static_cast<float>(s[i]) * inv65535;
            }
        }
    });

    LibRaw::dcraw_clear_mem(img);
    raw->recycle();
    return true;
}

static bool mapOrReadFd(int fd, std::vector<uint8_t>& fallbackBuf, const uint8_t*& outPtr, size_t& outSize, bool& outWasMapped) {
    outPtr = nullptr;
    outSize = 0;
    outWasMapped = false;
    if (fd < 0) return false;

    struct stat st{};
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        size_t sz = static_cast<size_t>(st.st_size);
        void* mapped = mmap(nullptr, sz, PROT_READ, MAP_PRIVATE, fd, 0);
        if (mapped != MAP_FAILED) {
            // Hint sequential read to kernel readahead on UFS 4.0
            madvise(mapped, sz, MADV_SEQUENTIAL);
            outPtr = static_cast<const uint8_t*>(mapped);
            outSize = sz;
            outWasMapped = true;
            return true;
        }
        // Fallback: pread into buffer
        fallbackBuf.resize(sz);
        size_t off = 0;
        while (off < sz) {
            ssize_t r = pread(fd, fallbackBuf.data() + off, sz - off, static_cast<off_t>(off));
            if (r <= 0) break;
            off += static_cast<size_t>(r);
        }
        if (off > 0) {
            outPtr = fallbackBuf.data();
            outSize = off;
            return true;
        }
    }

    // Stream fallback for pipes/virtual SAF fds without st_size
    lseek(fd, 0, SEEK_SET);
    uint8_t chunk[65536];
    ssize_t n;
    while ((n = read(fd, chunk, sizeof(chunk))) > 0) {
        fallbackBuf.insert(fallbackBuf.end(), chunk, chunk + n);
    }
    if (fallbackBuf.empty()) return false;
    outPtr = fallbackBuf.data();
    outSize = fallbackBuf.size();
    return true;
}

bool decodeRawFd(int fd, bool halfSize, ImageF32& outImage, std::string& outError) {
    std::vector<uint8_t> fallbackBuf;
    const uint8_t* ptr = nullptr;
    size_t sz = 0;
    bool wasMapped = false;
    if (!mapOrReadFd(fd, fallbackBuf, ptr, sz, wasMapped)) {
        outError = "Failed to read file descriptor";
        return false;
    }
    bool ok = decodeRawBuffer(ptr, sz, halfSize, outImage, outError);
    if (wasMapped && ptr) {
        munmap(const_cast<uint8_t*>(ptr), sz);
    }
    return ok;
}

bool decodeRawPreview(const uint8_t* data, size_t size, int maxDim, std::vector<uint32_t>& outArgb, int& outW, int& outH, std::string& outError) {
    ImageF32 img;
    if (!decodeRawBuffer(data, size, /*halfSize=*/true, img, outError)) {
        return false;
    }

    int srcW = img.width;
    int srcH = img.height;
    int longest = std::max(srcW, srcH);
    float scale = (longest > maxDim && maxDim > 0) ? (static_cast<float>(maxDim) / static_cast<float>(longest)) : 1.0f;
    outW = std::max(1, static_cast<int>(std::round(srcW * scale)));
    outH = std::max(1, static_cast<int>(std::round(srcH * scale)));
    outArgb.resize(static_cast<size_t>(outW) * static_cast<size_t>(outH));

    float sampleSum = 0.0f;
    int sampleCount = 0;
    int step = std::max(1, (srcW * srcH) / 4000);
    for (int i = 0; i < srcW * srcH; i += step) {
        float lum = 0.2126f * img.rgb[i * 3] + 0.7152f * img.rgb[i * 3 + 1] + 0.0722f * img.rgb[i * 3 + 2];
        sampleSum += lum;
        sampleCount++;
    }
    float avgLum = (sampleCount > 0) ? (sampleSum / sampleCount) : 0.05f;
    float gain = std::clamp(0.18f / std::max(avgLum, 0.002f), 1.0f, 18.0f);
    float invAsinh4 = 1.0f / std::asinh(4.0f);

    parallelForRows(outH, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            int sy = std::min(srcH - 1, static_cast<int>(y / scale));
            for (int x = 0; x < outW; ++x) {
                int sx = std::min(srcW - 1, static_cast<int>(x / scale));
                size_t idx = (static_cast<size_t>(sy) * srcW + sx) * 3;
                auto toByte = [&](float v) -> uint32_t {
                    float boosted = std::asinh(std::max(0.0f, v * gain) * 4.0f) * invAsinh4;
                    float srgb = std::pow(std::clamp(boosted, 0.0f, 1.0f), 1.0f / 2.2f);
                    return static_cast<uint32_t>(std::clamp(srgb * 255.0f, 0.0f, 255.0f));
                };
                uint32_t r = toByte(img.rgb[idx]);
                uint32_t g = toByte(img.rgb[idx + 1]);
                uint32_t b = toByte(img.rgb[idx + 2]);
                outArgb[static_cast<size_t>(y) * outW + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    });
    return true;
}

bool decodeRawPreviewFd(int fd, int maxDim, std::vector<uint32_t>& outArgb, int& outW, int& outH, std::string& outError) {
    std::vector<uint8_t> fallbackBuf;
    const uint8_t* ptr = nullptr;
    size_t sz = 0;
    bool wasMapped = false;
    if (!mapOrReadFd(fd, fallbackBuf, ptr, sz, wasMapped)) {
        outError = "Failed to read file descriptor";
        return false;
    }
    bool ok = decodeRawPreview(ptr, sz, maxDim, outArgb, outW, outH, outError);
    if (wasMapped && ptr) {
        munmap(const_cast<uint8_t*>(ptr), sz);
    }
    return ok;
}

} // namespace darksky
