#include "raw_decoder.h"

#include "third_party/LibRaw/libraw/libraw.h"
#include <algorithm>
#include <cmath>
#include <memory>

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

    // Configure for clean linear 16-bit astrophotography output
    auto& p = raw->imgdata.params;
    p.output_bps = 16;
    p.output_color = 1;      // sRGB linear primaries
    p.gamm[0] = 1.0;         // Strictly linear gamma (essential for accurate stacking & deconvolution)
    p.gamm[1] = 1.0;
    p.no_auto_bright = 1;    // Keep consistent brightness across all stacked frames
    p.use_camera_wb = 1;     // Preserve camera white balance
    p.half_size = halfSize ? 1 : 0; // Fast 2x2 bin when enabled
    p.user_qual = halfSize ? 0 : 3; // AHD demosaic for full-res
    p.highlight = 0;         // Clip highlights cleanly without magenta artifacts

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
    constexpr float inv65535 = 1.0f / 65535.0f;
    for (size_t i = 0; i < n; ++i) {
        outImage.rgb[i] = static_cast<float>(src[i]) * inv65535;
    }

    LibRaw::dcraw_clear_mem(img);
    raw->recycle();
    return true;
}

bool decodeRawPreview(const uint8_t* data, size_t size, int maxDim, std::vector<uint32_t>& outArgb, int& outW, int& outH, std::string& outError) {
    // Use half_size decode for accurate, orientation-corrected preview even for RAWs with small thumbs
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

    // Gentle auto-brighten preview so dark night skies are visible for sky-mask painting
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

    for (int y = 0; y < outH; ++y) {
        int sy = std::min(srcH - 1, static_cast<int>(y / scale));
        for (int x = 0; x < outW; ++x) {
            int sx = std::min(srcW - 1, static_cast<int>(x / scale));
            size_t idx = (static_cast<size_t>(sy) * srcW + sx) * 3;
            auto toByte = [&](float v) -> uint32_t {
                float boosted = std::asinh(std::max(0.0f, v * gain) * 4.0f) / std::asinh(4.0f);
                float srgb = std::pow(std::clamp(boosted, 0.0f, 1.0f), 1.0f / 2.2f);
                return static_cast<uint32_t>(std::clamp(srgb * 255.0f, 0.0f, 255.0f));
            };
            uint32_t r = toByte(img.rgb[idx]);
            uint32_t g = toByte(img.rgb[idx + 1]);
            uint32_t b = toByte(img.rgb[idx + 2]);
            outArgb[static_cast<size_t>(y) * outW + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    return true;
}

} // namespace darksky
