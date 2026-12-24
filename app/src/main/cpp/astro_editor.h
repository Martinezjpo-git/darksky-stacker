#pragma once

#include "geometry.h"
#include "image_types.h"
#include "sky_net.h"
#include "star_catalog.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace darksky {

// Non-destructive editor for a finished stack. The full-resolution image stays on disk and is memory
// mapped; a reduced proxy drives the live preview. Everything measured from the picture (light-pollution
// map, star list, noise, structure maps) is measured once and shared, so preview, 1:1 view and export
// apply the same numbers.
//
// Order of work, in linear light: lens and banding, light pollution, star sharpening, neutral sky.
// Then the stars are lifted off the sky, the sky loses its noise, both are stretched, the sky gets its detail and the stars their
// size, colour and number, and the two are put back together before contrast, colour and curves.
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

    // The neural network, shared by every editor. Without one the aiStars and aiNoise settings do nothing.
    static void setNet(std::shared_ptr<const SkyNet> net);
    static bool hasNet();

    EditParams autoParams();
    int starCount();

    // Red and blue gains that make the average star white, or that make the sky around a point grey.
    bool balanceFromStars(float& red, float& blue);
    bool balanceFromPoint(const EditParams& p, float x, float y, float radius, float& red, float& blue);

    // Renders the proxy as RGBA bytes. hist (optional) receives 4 x 256 bins: R, G, B, luminance.
    bool renderProxy(const EditParams& p, uint8_t* rgba, size_t stride, int32_t* hist);

    // Renders part of the full image, before cropping and turning. x, y, w, h are full-resolution pixels;
    // every `reduce` pixels become one output pixel, so the output is (w / reduce) x (h / reduce).
    bool renderRegion(const EditParams& p, int x, int y, int w, int h, int reduce, uint8_t* rgba, size_t stride);

    // Finished picture, cropped and turned. longEdge 0 keeps every pixel. progress gets 0..1 and returns
    // false to cancel. Pictures that need turning or scaling go through a temporary file in tmpDir.
    using Progress = std::function<bool(float)>;
    static void exportSize(const Geometry& g, int longEdge, int& w, int& h);
    bool exportTiff16(const EditParams& p, int longEdge, const std::string& path, const std::string& tmpDir, const Progress& progress);
    bool exportRgba(const EditParams& p, int longEdge, uint8_t* rgba, int w, int h, size_t stride, const std::string& tmpDir, const Progress& progress);

    // The untouched linear stack as 32-bit FITS, for Siril, PixInsight and the like.
    bool exportFits(const std::string& path) const;

private:
    // Planar working image covering part of the picture at 1/scale resolution.
    struct Tile {
        int x0 = 0, y0 = 0;  // full-resolution position of the first pixel
        int scale = 1;
        int w = 0, h = 0;
        Buffer<float> c[3];
        Buffer<float> sky;   // 0..1 sky weight per pixel
        void allocate(int width, int height);
        void place(const Tile& o); // same position and size, contents undefined
        size_t count() const { return static_cast<size_t>(w) * h; }
        void copyFrom(const Tile& o);
    };
    static constexpr int kGridX = 12, kGridY = 9;
    struct SkyStats {
        float grid[3][kGridX * kGridY] = {};
        float keep[3] = {0, 0, 0};    // floor left in place by light-pollution removal
        float cast[3] = {0, 0, 0};    // per-channel offset that neutralises the sky
        float skyLum = 0.0f;          // after removal
        float rawSky = 0.0f;          // before removal: sets the photon noise
        float darkSky = 0.0f;         // the darker sky, after everything
    };
    // Smooth maps of the starless sky at a fraction of the proxy size.
    struct SkyMap {
        int w = 0, h = 0, cell = 1;   // cell: full-resolution pixels per map pixel
        std::vector<float> v;
        void row(const Tile& t, int y, float* out) const;
    };
    static constexpr int kLevels = 5;
    struct Noise { float luma[kLevels] = {}, chroma[kLevels] = {}; };

    // --- Reading and measuring (astro_editor.cpp)
    void loadTile(int x, int y, int w, int h, int scale, bool fixHot, Tile& t) const;
    void maskRow(const Tile& t, int y, float* out) const;            // painted/detected mask, 0..1
    void skyModelRow(const Tile& t, int c, int y, float* out) const; // light-pollution map
    void updateStats(const EditParams& p, const std::vector<float>& lensKey);
    void measureBanding();
    void measureNoise(int scale);
    void ensureCatalog();

    // --- Linear stages (astro_editor.cpp, editor_detail.cpp)
    void correctLens(Tile& t, const EditParams& p) const;
    void weighSky(Tile& t) const;
    void removeLightPollution(Tile& t, const EditParams& p) const;
    void deconvolve(Tile& t, const EditParams& p) const;
    void neutralise(Tile& t, const EditParams& p) const;
    void denoise(Tile& t, const EditParams& p) const;
    // What the network makes of a tile, in linear light: the picture without stars, and without noise as well.
    struct Verdict {
        Buffer<float> bare[3], clean[3];
        Buffer<uint8_t> star; // within reach of a listed star that the network agrees is one
        bool empty() const { return bare[0].empty(); }
    };
    static bool wantsNet(const EditParams& p);
    void askNet(const Tile& t, Verdict& v) const;
    void rebuildUnderStars(const Tile& t, Verdict& v) const;
    void takeOffNoise(Tile& starless, const Verdict& v, const EditParams& p) const; // network or wavelets
    void linearStages(Tile& t, const EditParams& p) const;

    // --- Stars (editor_stars.cpp)
    static bool splits(const EditParams& p);
    void liftStars(const Tile& picture, const EditParams& p, const Verdict& v, Tile& starless) const;
    void shapeStars(const Tile& picture, const Tile& starless, const Tile& clean, const EditParams& p, Tile& withStars) const;
    void addStarLight(Tile& t, const EditParams& p) const; // glow and spikes
    int visibleStars(const EditParams& p) const;

    // --- Stretch, sky detail, finish
    void tone(Tile& t, const EditParams& p) const;
    static void starScreen(Tile& withStars, const Tile& starless); // toned pictures -> star layer
    void buildMaps(const Tile& toned, const EditParams& p);
    void shapeSky(Tile& t, const EditParams& p) const;
    void combine(Tile& sky, const Tile& stars, const EditParams& p) const;
    void finish(Tile& t, const EditParams& p) const;

    void prepare(const EditParams& p, int scale); // every measurement the other stages need
    void renderTile(Tile& t, const EditParams& p) const;
    int marginFor(const EditParams& p) const;
    void toRgba(const Tile& t, int row0, int rows, int col0, int cols, uint8_t* rgba, size_t stride) const;

    // --- Export (editor_export.cpp)
    using RowSink = std::function<bool(const uint16_t* rgb, int y, int rows)>; // rows of outW * 3 values
    bool renderRows(const EditParams& p, int reduce, int x0, int y0, int w, int h, const Progress& progress, const RowSink& sink);
    bool exportRows(const EditParams& p, int longEdge, const std::string& tmpDir, const Progress& progress, const RowSink& sink);

    int mWidth = 0, mHeight = 0;
    void* mMapped = nullptr;
    size_t mMappedBytes = 0;
    const float* mPixels = nullptr;
    MaskMap mMask;
    StarCatalog mCatalog;
    bool mCatalogDone = false;
    std::vector<float> mRowBand[3], mColBand[3];
    std::map<int, Noise> mNoise;
    SkyStats mStats;

    // Cached stages: moving a tone or colour dial does not redo denoising or star separation.
    Tile mProxy;                 // stack, reduced, lens-corrected
    Tile mLinear, mStarless;     // after the linear stages, and the same without stars
    Tile mClean;                 // starless, noise removed
    Tile mSkyToned, mStarToned;
    Verdict mVerdict;            // the network's, for mLinear
    std::vector<float> mKeyLens, mKeyStats, mKeyLinear, mKeyVerdict, mKeyStarless, mKeyClean, mKeyToned;

    SkyMap mHaze, mMid, mRed, mRough;
    float mHazeRef = 0.1f;
};

} // namespace darksky
