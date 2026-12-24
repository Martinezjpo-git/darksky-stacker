#pragma once

#include "image_types.h"
#include <algorithm>
#include <cmath>

namespace darksky {

// Crop, rotation and mirroring as one affine map from pixels of the finished picture to pixels of the stack.
struct Geometry {
    int outW = 0, outH = 0;
    double m[6] = {1, 0, 0, 0, 1, 0}; // sx = m0 ox + m1 oy + m2, sy = m3 ox + m4 oy + m5, for pixel centres
    bool plain = true;                // whole pixels, no turning: rows can be copied straight across

    static Geometry of(const EditParams& p, int w, int h) {
        Geometry g;
        const int turns = ((static_cast<int>(std::lround(p.rotate90)) % 4) + 4) % 4;
        const double fw = turns % 2 ? h : w, fh = turns % 2 ? w : h;
        const double a = std::clamp(static_cast<double>(p.straighten), -45.0, 45.0) * 3.14159265358979 / 180.0;
        const double ca = std::cos(a), sa = std::sin(a);
        // Enlarge just enough that no empty corner shows
        const double z = std::max(ca + std::fabs(sa) * fh / fw, ca + std::fabs(sa) * fw / fh);
        const double l = std::clamp<double>(p.cropLeft, 0.0, 0.98), t = std::clamp<double>(p.cropTop, 0.0, 0.98);
        const double r = std::clamp<double>(p.cropRight, l + 0.02, 1.0), b = std::clamp<double>(p.cropBottom, t + 0.02, 1.0);
        g.outW = std::max(1, static_cast<int>(std::lround((r - l) * fw / z)));
        g.outH = std::max(1, static_cast<int>(std::lround((b - t) * fh / z)));
        // Output pixel -> frame, relative to its centre
        double x0 = (l - 0.5) * fw / z, y0 = (t - 0.5) * fh / z;
        if (std::fabs(a) < 1e-6) { // land on whole pixels
            x0 = std::round(x0 + fw / 2) - fw / 2;
            y0 = std::round(y0 + fh / 2) - fh / 2;
            if (x0 + g.outW > fw / 2) x0 = fw / 2 - g.outW;
            if (y0 + g.outH > fh / 2) y0 = fh / 2 - g.outH;
        }
        // Undo the straightening turn, the mirroring and then the quarter turns
        double c[4] = {ca, sa, -sa, ca};
        const double mx = p.flipH > 0.5f ? -1.0 : 1.0, my = p.flipV > 0.5f ? -1.0 : 1.0;
        for (int i = 0; i < 2; ++i) { c[i] *= mx; c[2 + i] *= my; }
        static constexpr int kCos[4] = {1, 0, -1, 0}, kSin[4] = {0, 1, 0, -1};
        const double qc = kCos[turns], qs = kSin[turns];
        const double A = qc * c[0] + qs * c[2], B = qc * c[1] + qs * c[3], C = -qs * c[0] + qc * c[2], D = -qs * c[1] + qc * c[3];
        // Pixel centres sit at +0.5
        g.m[0] = A; g.m[1] = B; g.m[3] = C; g.m[4] = D;
        g.m[2] = A * (x0 + 0.5) + B * (y0 + 0.5) + w / 2.0 - 0.5;
        g.m[5] = C * (x0 + 0.5) + D * (y0 + 0.5) + h / 2.0 - 0.5;
        g.plain = turns == 0 && std::fabs(a) < 1e-6 && mx > 0 && my > 0;
        return g;
    }
    void toSource(double ox, double oy, double& sx, double& sy) const {
        sx = m[0] * ox + m[1] * oy + m[2];
        sy = m[3] * ox + m[4] * oy + m[5];
    }
};

} // namespace darksky
