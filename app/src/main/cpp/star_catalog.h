#pragma once

#include "image_types.h"
#include <algorithm>
#include <cstdint>
#include <vector>

namespace darksky {

struct CatalogStar {
    float x, y;       // full-resolution pixels
    float peak;       // luminance above the sky at the centre
    float flux;       // summed luminance above the sky
    float half;       // half width at half maximum of the narrow direction, px
    float reach;      // where the star has faded into the sky, px
    float colour[3];  // relative to its luminance
};

// Every star in the finished stack, brightest first. The editor thins, shrinks, recolours and removes stars
// from this one list, so the preview, the 1:1 view and the export always agree about which stars are which.
class StarCatalog {
public:
    void build(const float* rgb, int width, int height, const MaskMap* sky);
    void clear();

    const std::vector<CatalogStar>& stars() const { return mStars; }
    float typicalHalf() const { return mTypicalHalf; }
    float maxReach() const { return mMaxReach; }
    float burnLevel() const { return mBurn; } // luminance at which stars are clipped

    // Gains for red and blue that make the average star white.
    void neutralGains(float& red, float& blue) const;

    // Calls fn(index, star) for each star whose reach + pad touches the rectangle.
    template <typename Fn>
    void visit(float x0, float y0, float x1, float y1, float pad, Fn&& fn) const {
        if (mStars.empty()) return;
        const float grow = mMaxReach + pad;
        const int c0 = cell(x0 - grow, mCols), c1 = cell(x1 + grow, mCols), r0 = cell(y0 - grow, mRows), r1 = cell(y1 + grow, mRows);
        for (int r = r0; r <= r1; ++r) for (int c = c0; c <= c1; ++c) {
            const size_t k = static_cast<size_t>(r) * mCols + c;
            for (uint32_t i = mStart[k]; i < mStart[k + 1]; ++i) {
                const CatalogStar& s = mStars[mOrder[i]];
                const float g = s.reach + pad;
                if (s.x + g >= x0 && s.x - g <= x1 && s.y + g >= y0 && s.y - g <= y1) fn(static_cast<int>(mOrder[i]), s);
            }
        }
    }

private:
    static constexpr int kCell = 64;
    static int cell(float v, int n) { return std::min(n - 1, std::max(0, static_cast<int>(v / kCell))); }

    std::vector<CatalogStar> mStars;
    int mCols = 0, mRows = 0;
    std::vector<uint32_t> mStart, mOrder;
    float mTypicalHalf = 1.5f, mMaxReach = 0.0f, mBurn = 1.0f;
};

} // namespace darksky
