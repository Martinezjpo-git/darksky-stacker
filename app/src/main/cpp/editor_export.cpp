#include "astro_editor.h"
#include "edit_ops.h"

#include <cerrno>
#include <cstdio>
#include <memory>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace darksky {

using namespace ops;

namespace {

using File = std::unique_ptr<FILE, int (*)(FILE*)>;

// Scratch space for a rendered picture, on disk because it can be 250 MB. Unlinked at once, so it is gone
// even if the app is killed.
class ScratchImage {
public:
    ScratchImage(const std::string& dir, size_t bytes) : mBytes(bytes) {
        const std::string path = dir + "/render.tmp";
        ::unlink(path.c_str());
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) return;
        ::unlink(path.c_str());
        // posix_fallocate, not ftruncate: running out of space must fail here and not as a crash on writing
        int err;
        do { err = posix_fallocate(fd, 0, static_cast<off_t>(bytes)); } while (err == EINTR);
        if (err == 0) {
            void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (p != MAP_FAILED) data = static_cast<uint16_t*>(p);
        }
        ::close(fd);
    }
    ~ScratchImage() { if (data) munmap(data, mBytes); }
    ScratchImage(const ScratchImage&) = delete;
    ScratchImage& operator=(const ScratchImage&) = delete;
    uint16_t* data = nullptr;

private:
    size_t mBytes;
};

float cubic(float x) { // Catmull-Rom
    x = std::fabs(x);
    if (x < 1.0f) return (1.5f * x - 2.5f) * x * x + 1.0f;
    if (x < 2.0f) return ((-0.5f * x + 2.5f) * x - 4.0f) * x + 2.0f;
    return 0.0f;
}

} // namespace

// Renders x0, y0, w, h (full-resolution pixels) at 1/reduce, a band of rows at a time and top to bottom.
bool AstroEditor::renderRows(const EditParams& p, int reduce, int x0, int y0, int w, int h, const Progress& progress, const RowSink& sink) {
    prepare(p, reduce);
    // Tiles start on a fixed lattice so the hole-filling pyramid falls on the same pixels in every tile
    const int lattice = 128 * reduce, margin = ((marginFor(p) + reduce - 1) / reduce) * reduce;
    const int coreW = 2048 * reduce, coreH = (wantsNet(p) ? 1152 : 768) * reduce, outW = w / reduce;
    std::vector<uint16_t> band;
    for (int y = 0; y < h; y += coreH) {
        const int rows = std::min(coreH, h - y) / reduce;
        if (rows < 1) break;
        band.resize(static_cast<size_t>(rows) * outW * 3);
        for (int x = 0; x < w; x += coreW) {
            const int cols = std::min(coreW, w - x) / reduce;
            if (cols < 1) break;
            const int left = std::max(0, (x0 + x - margin) / lattice * lattice), top = std::max(0, (y0 + y - margin) / lattice * lattice);
            // The region may start between lattice points of a reduced view; shift the tile to match its phase
            const int px = (x0 + x - left) % reduce, py = (y0 + y - top) % reduce;
            const int tx = left + px, ty = top + py;
            const int right = std::min(mWidth, x0 + x + cols * reduce + margin), bottom = std::min(mHeight, y0 + y + rows * reduce + margin);
            Tile t;
            loadTile(tx, ty, right - tx, bottom - ty, reduce, p.hotPixels > 0.5f, t);
            renderTile(t, p);
            const int cx = (x0 + x - tx) / reduce, cy = (y0 + y - ty) / reduce;
            ParallelPool::instance().parallelFor(0, rows, [&](int a, int b) {
                for (int r = a; r < b; ++r) {
                    const size_t i = static_cast<size_t>(std::min(cy + r, t.h - 1)) * t.w + cx;
                    uint16_t* d = &band[(static_cast<size_t>(r) * outW + x / reduce) * 3];
                    for (int k = 0; k < cols; ++k) for (int c = 0; c < 3; ++c) d[k * 3 + c] = static_cast<uint16_t>(static_cast<int>(t.c[c][i + k] * 65535.0f + 0.5f));
                }
            }, 16);
        }
        if (!sink(band.data(), y / reduce, rows)) return false;
        if (progress && !progress(static_cast<float>(y / reduce + rows) / std::max(1, h / reduce))) return false;
    }
    return true;
}

void AstroEditor::exportSize(const Geometry& g, int longEdge, int& w, int& h) {
    w = g.outW;
    h = g.outH;
    const int longest = std::max(w, h);
    if (longEdge <= 0 || longEdge >= longest) return;
    w = std::max(1, static_cast<int>(std::lround(static_cast<double>(w) * longEdge / longest)));
    h = std::max(1, static_cast<int>(std::lround(static_cast<double>(h) * longEdge / longest)));
}

bool AstroEditor::exportRows(const EditParams& wanted, int longEdge, const std::string& tmpDir, const Progress& progress, const RowSink& sink) {
    if (!isOpen()) return false;
    const EditParams p = wanted.clean();
    const Geometry g = Geometry::of(p, mWidth, mHeight);
    int outW, outH;
    exportSize(g, longEdge, outW, outH);
    const double fx = static_cast<double>(g.outW) / outW, fy = static_cast<double>(g.outH) / outH;
    if (g.plain && outW == g.outW && outH == g.outH) {
        return renderRows(p, 1, static_cast<int>(std::lround(g.m[2])), static_cast<int>(std::lround(g.m[5])), outW, outH, progress, sink);
    }

    // Render upright, already reduced by a whole factor, then turn and scale the rest of the way
    const int reduce = std::max(1, static_cast<int>(std::min(fx, fy) + 1e-6));
    const int srcW = mWidth / reduce, srcH = mHeight / reduce;
    double m[6];
    // Output pixel centre -> stack pixel -> pixel of the reduced render
    m[0] = g.m[0] * fx / reduce; m[1] = g.m[1] * fy / reduce;
    m[3] = g.m[3] * fx / reduce; m[4] = g.m[4] * fy / reduce;
    m[2] = (g.m[0] * (0.5 * fx - 0.5) + g.m[1] * (0.5 * fy - 0.5) + g.m[2] + 0.5) / reduce - 0.5;
    m[5] = (g.m[3] * (0.5 * fx - 0.5) + g.m[4] * (0.5 * fy - 0.5) + g.m[5] + 0.5) / reduce - 0.5;
    double lx = 1e18, ly = 1e18, hx = -1e18, hy = -1e18;
    for (int k = 0; k < 4; ++k) {
        const double ox = k & 1 ? outW - 1 : 0, oy = k & 2 ? outH - 1 : 0, sx = m[0] * ox + m[1] * oy + m[2], sy = m[3] * ox + m[4] * oy + m[5];
        lx = std::min(lx, sx); hx = std::max(hx, sx); ly = std::min(ly, sy); hy = std::max(hy, sy);
    }
    const float soften = std::max(1.0f, static_cast<float>(std::max(fx, fy) / reduce)); // widen the kernel when shrinking
    const int reach = static_cast<int>(std::ceil(2.0f * soften));
    const int bx = std::clamp(static_cast<int>(std::floor(lx)) - reach, 0, srcW - 1), by = std::clamp(static_cast<int>(std::floor(ly)) - reach, 0, srcH - 1);
    const int bw = std::clamp(static_cast<int>(std::ceil(hx)) + reach + 1, bx + 1, srcW) - bx, bh = std::clamp(static_cast<int>(std::ceil(hy)) + reach + 1, by + 1, srcH) - by;

    ScratchImage scratch(tmpDir, static_cast<size_t>(bw) * bh * 3 * sizeof(uint16_t));
    if (!scratch.data) return false;
    const bool ok = renderRows(p, reduce, bx * reduce, by * reduce, bw * reduce, bh * reduce,
                               [&](float f) { return !progress || progress(f * 0.85f); },
                               [&](const uint16_t* rgb, int y, int rows) {
        std::memcpy(scratch.data + static_cast<size_t>(y) * bw * 3, rgb, static_cast<size_t>(rows) * bw * 6);
        return true;
    });
    if (!ok) return false;

    std::vector<uint16_t> out;
    constexpr int kBand = 256;
    for (int y = 0; y < outH; y += kBand) {
        const int rows = std::min(kBand, outH - y);
        out.resize(static_cast<size_t>(rows) * outW * 3);
        ParallelPool::instance().parallelFor(0, rows, [&](int a, int b) {
            std::vector<float> wx(2 * reach + 1), wy(2 * reach + 1);
            for (int r = a; r < b; ++r) for (int x = 0; x < outW; ++x) {
                const double sx = m[0] * x + m[1] * (y + r) + m[2] - bx, sy = m[3] * x + m[4] * (y + r) + m[5] - by;
                const int ix = static_cast<int>(std::floor(sx + 1e-6)), iy = static_cast<int>(std::floor(sy + 1e-6));
                uint16_t* d = &out[(static_cast<size_t>(r) * outW + x) * 3];
                float total = 0.0f, tx = 0.0f;
                for (int k = 0; k <= 2 * reach; ++k) {
                    wx[k] = cubic(static_cast<float>(ix + k - reach - sx) / soften);
                    wy[k] = cubic(static_cast<float>(iy + k - reach - sy) / soften);
                    tx += wx[k];
                    total += wy[k];
                }
                total *= tx;
                float sum[3] = {0, 0, 0}, lo[3] = {65535, 65535, 65535}, hi[3] = {0, 0, 0};
                for (int j = 0; j <= 2 * reach; ++j) {
                    if (std::fabs(wy[j]) < 1e-5f) continue;
                    const uint16_t* row = scratch.data + static_cast<size_t>(std::clamp(iy + j - reach, 0, bh - 1)) * bw * 3;
                    for (int k = 0; k <= 2 * reach; ++k) {
                        if (std::fabs(wx[k]) < 1e-5f) continue;
                        const uint16_t* q = row + static_cast<size_t>(std::clamp(ix + k - reach, 0, bw - 1)) * 3;
                        const float w = wx[k] * wy[j];
                        for (int c = 0; c < 3; ++c) {
                            const float v = q[c];
                            sum[c] += v * w;
                            lo[c] = std::min(lo[c], v);
                            hi[c] = std::max(hi[c], v);
                        }
                    }
                }
                // Holding the result within its neighbours stops dark rings forming around stars
                for (int c = 0; c < 3; ++c) d[c] = static_cast<uint16_t>(std::clamp(sum[c] / total, lo[c], hi[c]) + 0.5f);
            }
        }, 8);
        if (!sink(out.data(), y, rows)) return false;
        if (progress && !progress(0.85f + 0.15f * static_cast<float>(y + rows) / outH)) return false;
    }
    return true;
}

bool AstroEditor::exportRgba(const EditParams& p, int longEdge, uint8_t* rgba, int w, int h, size_t stride, const std::string& tmpDir, const Progress& progress) {
    int ew, eh;
    if (!isOpen()) return false;
    exportSize(Geometry::of(p.clean(), mWidth, mHeight), longEdge, ew, eh);
    if (w != ew || h != eh || stride < static_cast<size_t>(w) * 4) return false;
    return exportRows(p, longEdge, tmpDir, progress, [&](const uint16_t* rgb, int y, int rows) {
        ParallelPool::instance().parallelFor(0, rows, [&](int a, int b) {
            for (int r = a; r < b; ++r) {
                const uint16_t* s = rgb + static_cast<size_t>(r) * w * 3;
                uint8_t* d = rgba + static_cast<size_t>(y + r) * stride;
                uint32_t n = (static_cast<uint32_t>(y + r) + 1) * 2654435761u;
                for (int x = 0; x < w; ++x) {
                    n = n * 1664525u + 1013904223u;
                    for (int c = 0; c < 3; ++c) d[x * 4 + c] = static_cast<uint8_t>(std::min<uint32_t>((s[x * 3 + c] * 255u + (n >> 16)) >> 16, 255u));
                    d[x * 4 + 3] = 255;
                }
            }
        }, 16);
        return true;
    });
}

bool AstroEditor::exportTiff16(const EditParams& p, int longEdge, const std::string& path, const std::string& tmpDir, const Progress& progress) {
    if (!isOpen()) return false;
    int w, h;
    exportSize(Geometry::of(p.clean(), mWidth, mHeight), longEdge, w, h);
    File f(std::fopen(path.c_str(), "wbe"), std::fclose);
    if (!f) return false;

    // Little-endian baseline TIFF, one uncompressed strip.
    std::vector<uint8_t> head;
    auto u16 = [&](uint32_t v) { head.push_back(v & 255); head.push_back((v >> 8) & 255); };
    auto u32 = [&](uint32_t v) { u16(v & 0xFFFF); u16(v >> 16); };
    const char software[] = "DarkSky Stacker";
    const uint32_t entries = 14, extra = 8 + 2 + entries * 12 + 4;
    const uint32_t bitsAt = extra, resAt = extra + 8, softAt = resAt + 8, pixelsAt = (softAt + sizeof software + 15) & ~15u;
    auto entry = [&](uint32_t tag, uint32_t type, uint32_t count, uint32_t v) { u16(tag); u16(type); u32(count); u32(v); };
    head.push_back('I'); head.push_back('I'); u16(42); u32(8);
    u16(entries);
    entry(256, 4, 1, w);
    entry(257, 4, 1, h);
    entry(258, 3, 3, bitsAt);
    entry(259, 3, 1, 1);
    entry(262, 3, 1, 2);
    entry(273, 4, 1, pixelsAt);
    entry(277, 3, 1, 3);
    entry(278, 4, 1, h);
    entry(279, 4, 1, static_cast<uint32_t>(static_cast<uint64_t>(w) * h * 6));
    entry(282, 5, 1, resAt);
    entry(283, 5, 1, resAt);
    entry(284, 3, 1, 1);
    entry(296, 3, 1, 2);
    entry(305, 2, sizeof software, softAt);
    u32(0);
    u16(16); u16(16); u16(16); u16(0);
    u32(300); u32(1);
    head.insert(head.end(), software, software + sizeof software);
    head.resize(pixelsAt, 0);
    if (std::fwrite(head.data(), 1, head.size(), f.get()) != head.size()) return false;
    const bool ok = exportRows(p, longEdge, tmpDir, progress, [&](const uint16_t* rgb, int, int rows) {
        const size_t n = static_cast<size_t>(rows) * w * 3;
        return std::fwrite(rgb, 2, n, f.get()) == n;
    });
    return ok && std::fflush(f.get()) == 0;
}

bool AstroEditor::exportFits(const std::string& path) const {
    if (!isOpen()) return false;
    File f(std::fopen(path.c_str(), "wbe"), std::fclose);
    if (!f) return false;
    std::string head;
    auto card = [&](const char* text) {
        std::string line(text);
        line.resize(80, ' ');
        head += line;
    };
    char b[96];
    card("SIMPLE  =                    T");
    card("BITPIX  =                  -32");
    card("NAXIS   =                    3");
    std::snprintf(b, sizeof b, "NAXIS1  = %20d", mWidth); card(b);
    std::snprintf(b, sizeof b, "NAXIS2  = %20d", mHeight); card(b);
    card("NAXIS3  =                    3");
    card("ROWORDER= 'TOP-DOWN'");
    card("PROGRAM = 'DarkSky Stacker'");
    card("END");
    head.resize((head.size() + 2879) / 2880 * 2880, ' ');
    if (std::fwrite(head.data(), 1, head.size(), f.get()) != head.size()) return false;
    std::vector<uint32_t> row(mWidth);
    for (int c = 0; c < 3; ++c) for (int y = 0; y < mHeight; ++y) {
        const float* s = mPixels + static_cast<size_t>(y) * mWidth * 3 + c;
        for (int x = 0; x < mWidth; ++x) {
            uint32_t v;
            std::memcpy(&v, s + x * 3, 4);
            row[x] = __builtin_bswap32(v);
        }
        if (std::fwrite(row.data(), 4, row.size(), f.get()) != row.size()) return false;
    }
    const size_t bytes = static_cast<size_t>(mWidth) * mHeight * 12, pad = (2880 - bytes % 2880) % 2880;
    const std::vector<char> zero(pad, 0);
    return std::fwrite(zero.data(), 1, pad, f.get()) == pad && std::fflush(f.get()) == 0;
}

} // namespace darksky
