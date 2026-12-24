#pragma once

#include "image_types.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace darksky {

// Non-destructive editor for a finished stack. The full-resolution image stays on disk and is memory
// mapped; a reduced proxy drives the live preview. Everything measured from the picture (light-pollution
// map, sky floor, haze map) comes from the proxy, so preview, 1:1 view and export apply the same numbers.
class AstroEditor {
public:
    AstroEditor() = default;
    ~AstroEditor() { close(); }
    AstroEditor(const AstroEditor&) = delete;
    AstroEditor& operator=(const AstroEditor&) = delete;

    bool open(const std::string& workDir, int proxyLongEdge);
    void close();
    bool isOpen() const { return mPixels != nullptr; }

    int fullWidth() const { return mWidth; }
    int fullHeight() const { return mHeight; }
    int proxyWidth() const { return mProxy.w; }
    int proxyHeight() const { return mProxy.h; }

    EditParams autoParams();

    // Renders the proxy as RGBA bytes. hist (optional) receives 4 x 256 bins: R, G, B, luminance.
    bool renderProxy(const EditParams& p, uint8_t* rgba, size_t stride, int32_t* hist);

    // Renders part of the full image. x, y, w, h are full-resolution pixels; every `reduce` pixels become
    // one output pixel, so the output is (w / reduce) x (h / reduce).
    bool renderRegion(const EditParams& p, int x, int y, int w, int h, int reduce, uint8_t* rgba, size_t stride);

    // Full-resolution export, in strips. progress gets 0..1 and returns false to cancel.
    using Progress = std::function<bool(float)>;
    bool exportTiff16(const EditParams& p, const std::string& path, const Progress& progress);
    bool exportRgba(const EditParams& p, uint8_t* rgba, size_t stride, const Progress& progress);

private:
    // Planar working image covering part of the picture at 1/scale resolution.
    struct Tile {
        int x0 = 0, y0 = 0;  // full-resolution position of the first pixel
        int scale = 1;
        int w = 0, h = 0;
        Buffer<float> c[3];
        Buffer<float> sky;   // 0..1 sky weight per pixel
        void allocate(int width, int height);
        size_t count() const { return static_cast<size_t>(w) * h; }
        void copyFrom(const Tile& o);
    };
    static constexpr int kGridX = 12, kGridY = 9;
    struct SkyStats {
        float grid[3][kGridX * kGridY] = {};
        float keep[3] = {0, 0, 0};    // floor left in place by light-pollution removal
        float cast[3] = {0, 0, 0};    // per-channel offset that neutralises the sky
        float skyLum = 0.0f;
    };

    void loadTile(int x, int y, int w, int h, int scale, Tile& t) const;
    void updateStats(const EditParams& p);
    void weighSky(Tile& t) const;
    void removeLightPollution(Tile& t, const EditParams& p) const;
    void deconvolve(Tile& t, const EditParams& p) const;
    void neutralise(Tile& t, const EditParams& p) const;
    void tone(Tile& t, const EditParams& p) const;
    void reduceStars(Tile& t, const EditParams& p) const;
    void liftHaze(Tile& t, const EditParams& p) const;
    void denoise(Tile& t, const EditParams& p) const;
    void finish(Tile& t, const EditParams& p) const;
    void buildHazeMap(const Tile& toned);
    void prepare(const EditParams& p); // stats + haze map for these params
    void renderTile(Tile& t, const EditParams& p) const;
    int marginFor(const EditParams& p) const;
    void maskRow(const Tile& t, int y, float* out) const;           // painted/detected mask, 0..1
    void skyModelRow(const Tile& t, int c, int y, float* out) const; // light-pollution map
    void toRgba(const Tile& t, int row0, int rows, int col0, int cols, uint8_t* rgba, size_t stride) const;
    using StripSink = std::function<bool(const Tile&, int tileRow, int rows, int y)>;
    bool forEachStrip(const EditParams& p, const Progress& progress, const StripSink& sink);

    int mWidth = 0, mHeight = 0;
    void* mMapped = nullptr;
    size_t mMappedBytes = 0;
    const float* mPixels = nullptr;
    MaskMap mMask;
    Tile mProxy;

    // Cached stages: moving a tone or colour dial does not redo deconvolution.
    Tile mStageA, mStageB;
    std::vector<float> mKeyStats, mKeyA, mKeyB;
    SkyStats mStats;
    int mHazeW = 0, mHazeH = 0;
    std::vector<float> mHaze;
};

} // namespace darksky
