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

namespace {

// Opens up the few protected LibRaw fields that decide whether the fast Bayer path is safe.
class RawFile : public LibRaw {
public:
    bool isPlainBayer() {
        const auto& id = imgdata.idata;
        const auto& io = libraw_internal_data.internal_output_params;
        if (!imgdata.rawdata.raw_image || id.filters <= 1000 || id.colors != 3 || id.is_foveon) return false;
        if (io.fuji_width || io.zero_is_bad || io.raw_color || is_phaseone_compressed()) return false;
        if (std::abs(imgdata.sizes.pixel_aspect - 1.0) > 0.005 || imgdata.color.as_shot_wb_applied) return false;
        for (int r = 0; r < 8; ++r) {
            for (int c = 0; c < 8; ++c) {
                if (FC(r, c) != FC(r & 1, c & 1)) return false;
                if (imgdata.color.white[r][c]) return false; // WB from an embedded white patch: LibRaw's job
            }
        }
        int seen[3] = {0, 0, 0};
        for (int i = 0; i < 4; ++i) seen[FC(i >> 1, i & 1) == 3 ? 1 : FC(i >> 1, i & 1)]++;
        return seen[0] == 1 && seen[1] == 2 && seen[2] == 1;
    }
    void normaliseBlackLevels() { adjust_bl(); }
};

inline uint16_t toCode(float linear) {
    return static_cast<uint16_t>(std::clamp(linear * kLinearToCode + kCodeZero + 0.5f, 0.0f, 65535.0f));
}

struct BayerCalibration {
    float black[2][2];
    float gain[2][2];
    int channel[2][2]; // 0 = R, 1 = G, 2 = B
    float matrix[3][3];
};

// Camera RGB rows -> linear sRGB codes. Each channel is clipped at sensor saturation first, so blown star
// cores come out white instead of magenta.
void writeRow(const float* __restrict r, const float* __restrict g, const float* __restrict b, int w,
              const float m[3][3], uint16_t* __restrict out) {
    const float m00 = m[0][0] * kLinearToCode, m01 = m[0][1] * kLinearToCode, m02 = m[0][2] * kLinearToCode;
    const float m10 = m[1][0] * kLinearToCode, m11 = m[1][1] * kLinearToCode, m12 = m[1][2] * kLinearToCode;
    const float m20 = m[2][0] * kLinearToCode, m21 = m[2][1] * kLinearToCode, m22 = m[2][2] * kLinearToCode;
    const float bias = kCodeZero + 0.5f;
    for (int x = 0; x < w; ++x) {
        const float cr = std::min(r[x], 1.0f), cg = std::min(g[x], 1.0f), cb = std::min(b[x], 1.0f);
        const float o0 = std::min(std::max(m00 * cr + m01 * cg + m02 * cb + bias, 0.0f), 65535.0f);
        const float o1 = std::min(std::max(m10 * cr + m11 * cg + m12 * cb + bias, 0.0f), 65535.0f);
        const float o2 = std::min(std::max(m20 * cr + m21 * cg + m22 * cb + bias, 0.0f), 65535.0f);
        out[x * 3] = static_cast<uint16_t>(static_cast<int>(o0));
        out[x * 3 + 1] = static_cast<uint16_t>(static_cast<int>(o1));
        out[x * 3 + 2] = static_cast<uint16_t>(static_cast<int>(o2));
    }
}

// 2x2 binning: every output pixel is one R, the mean of two G, and one B.
void binHalf(const uint16_t* raw, size_t pitch, int w, int h, const BayerCalibration& cal, Frame& out) {
    out.allocate(w / 2, h / 2);
    const int ow = out.width;
    parallelForRows(out.height, [&](int y0, int y1) {
        std::vector<float> plane[3] = {std::vector<float>(ow), std::vector<float>(ow), std::vector<float>(ow)};
        for (int y = y0; y < y1; ++y) {
            for (auto& p : plane) std::fill(p.begin(), p.end(), 0.0f);
            for (int sy = 0; sy < 2; ++sy) {
                const uint16_t* row = raw + static_cast<size_t>(y * 2 + sy) * pitch;
                for (int sx = 0; sx < 2; ++sx) {
                    const int c = cal.channel[sy][sx];
                    const float bl = cal.black[sy][sx];
                    const float gn = cal.gain[sy][sx] * (c == 1 ? 0.5f : 1.0f);
                    const uint16_t* __restrict src = row + sx;
                    float* __restrict dst = plane[c].data();
                    for (int x = 0; x < ow; ++x) dst[x] += (static_cast<float>(src[x * 2]) - bl) * gn;
                }
            }
            writeRow(plane[0].data(), plane[1].data(), plane[2].data(), ow, cal.matrix, &out.rgb[static_cast<size_t>(y) * ow * 3]);
        }
    });
}

// Full-resolution demosaic with the linear 5x5 gradient-corrected filters of Malvar, He & Cutler (ICASSP 2004).
// Being linear matters here: averaging demosaiced frames equals demosaicing the averaged mosaic, and
// subtracting a demosaiced master dark is exact.
void demosaicFull(const uint16_t* raw, size_t pitch, int w, int h, const BayerCalibration& cal, Frame& out) {
    out.allocate(w, h);
    constexpr int kPad = 4;
    parallelForRows(h, [&](int y0, int y1) {
        const int stride = w + 2 * kPad;
        std::vector<float> ring(static_cast<size_t>(stride) * 5);
        std::vector<float> r(w), g(w), b(w), gAt(w), hz(w), vt(w), dg(w);

        auto loadRow = [&](int y, float* dst) {
            const int ry = y < 0 ? -y : (y >= h ? 2 * (h - 1) - y : y); // mirror keeps the colour phase
            const uint16_t* src = raw + static_cast<size_t>(ry) * pitch;
            const float b0 = cal.black[ry & 1][0], b1 = cal.black[ry & 1][1];
            const float g0 = cal.gain[ry & 1][0], g1 = cal.gain[ry & 1][1];
            float* d = dst + kPad;
            for (int x = 0; x + 1 < w; x += 2) {
                d[x] = std::min((static_cast<float>(src[x]) - b0) * g0, 1.0f);
                d[x + 1] = std::min((static_cast<float>(src[x + 1]) - b1) * g1, 1.0f);
            }
            if (w & 1) d[w - 1] = std::min((static_cast<float>(src[w - 1]) - b0) * g0, 1.0f);
            for (int k = 1; k <= 2; ++k) {
                d[-k] = d[k];
                d[w - 1 + k] = d[w - 1 - k];
            }
        };
        auto slot = [&](int y) { return ring.data() + static_cast<size_t>((y + 10) % 5) * stride; };
        for (int y = y0 - 2; y < y0 + 2; ++y) loadRow(y, slot(y));

        for (int y = y0; y < y1; ++y) {
            loadRow(y + 2, slot(y + 2));
            const float* __restrict nn = slot(y - 2) + kPad;
            const float* __restrict n = slot(y - 1) + kPad;
            const float* __restrict c = slot(y) + kPad;
            const float* __restrict s = slot(y + 1) + kPad;
            const float* __restrict ss = slot(y + 2) + kPad;
            for (int x = 0; x < w; ++x) {
                const float ns = n[x] + s[x], ew = c[x - 1] + c[x + 1];
                const float ns2 = nn[x] + ss[x], ew2 = c[x - 2] + c[x + 2];
                const float diag = n[x - 1] + n[x + 1] + s[x - 1] + s[x + 1];
                gAt[x] = 0.5f * c[x] + 0.25f * (ns + ew) - 0.125f * (ns2 + ew2);
                hz[x] = 0.625f * c[x] + 0.5f * ew - 0.125f * (diag + ew2) + 0.0625f * ns2;
                vt[x] = 0.625f * c[x] + 0.5f * ns - 0.125f * (diag + ns2) + 0.0625f * ew2;
                dg[x] = 0.75f * c[x] + 0.25f * diag - 0.1875f * (ns2 + ew2);
            }
            // This row holds green plus one of red/blue. `own` is the colour measured on this row.
            const int cx = cal.channel[y & 1][0] == 1 ? 1 : 0;
            const int own = cal.channel[y & 1][cx];
            float* __restrict ownRow = own == 0 ? r.data() : b.data();
            float* __restrict otherRow = own == 0 ? b.data() : r.data();
            float* __restrict green = g.data();
            for (int x = cx; x < w; x += 2) {
                ownRow[x] = c[x];
                green[x] = gAt[x];
                otherRow[x] = dg[x];
            }
            for (int x = 1 - cx; x < w; x += 2) {
                ownRow[x] = hz[x];
                green[x] = c[x];
                otherRow[x] = vt[x];
            }
            writeRow(r.data(), g.data(), b.data(), w, cal.matrix, &out.rgb[static_cast<size_t>(y) * w * 3]);
        }
    });
}

// Applies the camera orientation flag (LibRaw flip codes: 3 = 180, 5 = 90 CCW, 6 = 90 CW).
void applyOrientation(Frame& f, int flip) {
    if (flip != 3 && flip != 5 && flip != 6) return;
    Frame src = std::move(f);
    const bool swap = flip & 4;
    f = Frame{};
    f.binSkew = swap ? -src.binSkew : src.binSkew;
    f.allocate(swap ? src.height : src.width, swap ? src.width : src.height);
    const int sw = src.width, sh = src.height, dw = f.width;
    constexpr int kBlock = 32;
    ParallelPool::instance().parallelFor(0, (f.height + kBlock - 1) / kBlock, [&](int b0, int b1) {
        for (int by = b0; by < b1; ++by) {
            for (int bx = 0; bx < dw; bx += kBlock) {
                for (int y = by * kBlock; y < std::min(f.height, (by + 1) * kBlock); ++y) {
                    for (int x = bx; x < std::min(dw, bx + kBlock); ++x) {
                        int sr = swap ? x : y, sc = swap ? y : x;
                        if (flip & 2) sr = sh - 1 - sr;
                        if (flip & 1) sc = sw - 1 - sc;
                        std::memcpy(&f.rgb[(static_cast<size_t>(y) * dw + x) * 3], &src.rgb[(static_cast<size_t>(sr) * sw + sc) * 3], 6);
                    }
                }
            }
        }
    }, 1);
}

bool decodeBayer(RawFile& raw, const DecodeOptions& opt, Frame& out, WhiteBalance& usedWb) {
    WhiteBalance wb = opt.lockWb;
    if (!wb.valid()) {
        for (int i = 0; i < 4; ++i) wb.mul[i] = raw.imgdata.color.cam_mul[i];
        if (!wb.valid()) return false; // no camera WB recorded: let LibRaw estimate one
    }
    if (wb.mul[3] <= 0.0f) wb.mul[3] = wb.mul[1];

    raw.normaliseBlackLevels();
    const auto& col = raw.imgdata.color;
    if (col.cblack[4] || col.cblack[5] || col.maximum <= col.black) return false;

    BayerCalibration cal{};
    const float smallest = *std::min_element(wb.mul, wb.mul + 4);
    const float range = static_cast<float>(col.maximum - col.black);
    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 2; ++c) {
            const int site = raw.FC(r, c);
            cal.black[r][c] = static_cast<float>(col.cblack[site]);
            cal.gain[r][c] = wb.mul[site] / smallest / range;
            cal.channel[r][c] = site == 3 ? 1 : site;
        }
    }
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) cal.matrix[i][j] = col.rgb_cam[i][j];

    const auto& s = raw.imgdata.sizes;
    const int w = std::min<int>(s.width, s.raw_width - s.left_margin);
    const int h = std::min<int>(s.height, s.raw_height - s.top_margin);
    if (w < 16 || h < 16) return false;
    const size_t pitch = s.raw_pitch / 2;
    const uint16_t* origin = raw.imgdata.rawdata.raw_image + static_cast<size_t>(s.top_margin) * pitch + s.left_margin;
    out.binSkew = 0.0f;
    if (opt.halfSize) {
        binHalf(origin, pitch, w, h, cal, out);
        float weight[3], total = 0.0f;
        for (int c = 0; c < 3; ++c) {
            weight[c] = 0.2126f * cal.matrix[0][c] + 0.7152f * cal.matrix[1][c] + 0.0722f * cal.matrix[2][c];
            total += weight[c];
        }
        const float diagonal = cal.channel[0][0] == 1 ? 1.0f : -1.0f; // green on the main or anti-diagonal
        out.binSkew = diagonal * 0.0625f * (weight[1] - weight[0] - weight[2]) / total;
    } else demosaicFull(origin, pitch, w, h, cal, out);
    applyOrientation(out, s.flip);
    usedWb = wb;
    return true;
}

bool decodeWithLibRaw(RawFile& raw, const DecodeOptions& opt, Frame& out, WhiteBalance& usedWb, std::string& err) {
    auto& p = raw.imgdata.params;
    p.output_bps = 16;
    p.output_color = 1;        // sRGB primaries
    p.gamm[0] = p.gamm[1] = 1; // linear
    p.no_auto_bright = 1;
    p.adjust_maximum_thr = 0;  // otherwise the white level follows each frame's brightest pixel
    p.use_camera_wb = 1;
    if (opt.lockWb.valid()) {
        p.use_camera_wb = 0;
        for (int i = 0; i < 4; ++i) p.user_mul[i] = opt.lockWb.mul[i];
    }
    // Leave p.threshold and p.aber at their defaults: with either on, X-Trans files can write out of bounds
    // (CVE-2026-135176, not fixed in the bundled LibRaw).
    p.half_size = opt.halfSize ? 1 : 0;
    p.user_qual = opt.halfSize ? 0 : 2;
    p.highlight = 0;

    int ret = raw.dcraw_process();
    if (ret != LIBRAW_SUCCESS) {
        err = std::string("LibRaw dcraw_process failed: ") + libraw_strerror(ret);
        return false;
    }
    for (int i = 0; i < 4; ++i) usedWb.mul[i] = opt.lockWb.valid() ? opt.lockWb.mul[i] : raw.imgdata.color.pre_mul[i];

    int code = 0;
    std::unique_ptr<libraw_processed_image_t, void (*)(libraw_processed_image_t*)> img(raw.dcraw_make_mem_image(&code), LibRaw::dcraw_clear_mem);
    if (!img || code != LIBRAW_SUCCESS) {
        err = std::string("LibRaw image failed: ") + libraw_strerror(code);
        return false;
    }
    if (img->type != LIBRAW_IMAGE_BITMAP || (img->colors != 3 && img->colors != 1) || img->bits != 16) {
        err = "Unexpected LibRaw output format";
        return false;
    }
    out.allocate(img->width, img->height);
    const uint16_t* src = reinterpret_cast<const uint16_t*>(img->data);
    const int ch = img->colors, w = img->width;
    parallelForRows(img->height, [&](int y0, int y1) {
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) {
            for (int c = 0; c < 3; ++c) out.rgb[i * 3 + c] = toCode(src[i * ch + (ch == 3 ? c : 0)] * (1.0f / 65535.0f));
        }
    });
    return true;
}

// Whole file as one contiguous block: mmap when possible, otherwise read into memory.
class FileBytes {
public:
    explicit FileBytes(int fd) {
        struct stat st{};
        if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 0) {
            void* m = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (m != MAP_FAILED) {
                madvise(m, st.st_size, MADV_WILLNEED); // start readahead while LibRaw parses the header
                mMapped = m;
                data = static_cast<const uint8_t*>(m);
                size = st.st_size;
                return;
            }
        }
        if (fd < 0) return;
        lseek(fd, 0, SEEK_SET);
        std::vector<uint8_t> chunk(1 << 20);
        ssize_t n;
        while ((n = read(fd, chunk.data(), chunk.size())) > 0) mRead.insert(mRead.end(), chunk.begin(), chunk.begin() + n);
        data = mRead.data();
        size = mRead.size();
    }
    ~FileBytes() { if (mMapped) munmap(mMapped, size); }
    FileBytes(const FileBytes&) = delete;
    FileBytes& operator=(const FileBytes&) = delete;

    const uint8_t* data = nullptr;
    size_t size = 0;

private:
    void* mMapped = nullptr;
    std::vector<uint8_t> mRead;
};

} // namespace

bool decodeRawBuffer(const uint8_t* data, size_t size, const DecodeOptions& opt, Frame& out, WhiteBalance& usedWb, std::string& err) {
    if (!data || size == 0) {
        err = "Empty input buffer";
        return false;
    }
    auto raw = std::make_unique<RawFile>();
    int ret = raw->open_buffer(const_cast<uint8_t*>(data), size);
    // LibRaw fills in what is missing from a file cut short and calls it a success. Such a frame is part
    // black and must not reach the stack. (A negative offset is how it reports the end of the file.)
    bool cutShort = false;
    raw->set_dataerror_handler([](void* flag, const char*, const INT64 offset) { if (offset < 0) *static_cast<bool*>(flag) = true; }, &cutShort);
    if (ret == LIBRAW_SUCCESS) ret = raw->unpack();
    if (ret == LIBRAW_SUCCESS && cutShort) ret = LIBRAW_IO_ERROR;
    if (ret != LIBRAW_SUCCESS) {
        err = std::string("RAW decode failed: ") + libraw_strerror(ret);
        return false;
    }
    if (!opt.forceLibRaw && raw->isPlainBayer() && decodeBayer(*raw, opt, out, usedWb)) return true;
    return decodeWithLibRaw(*raw, opt, out, usedWb, err);
}

bool decodeRawFd(int fd, const DecodeOptions& opt, Frame& out, WhiteBalance& usedWb, std::string& err) {
    FileBytes file(fd);
    if (!file.data) {
        err = "Failed to read file descriptor";
        return false;
    }
    return decodeRawBuffer(file.data, file.size, opt, out, usedWb, err);
}

bool extractThumbnailFd(int fd, std::vector<uint8_t>& jpeg) {
    FileBytes file(fd);
    if (!file.data) return false;
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_buffer(const_cast<uint8_t*>(file.data), file.size) != LIBRAW_SUCCESS || raw->unpack_thumb() != LIBRAW_SUCCESS) return false;
    const auto& t = raw->imgdata.thumbnail;
    if (t.tformat != LIBRAW_THUMBNAIL_JPEG || !t.thumb || t.tlength == 0) return false;
    jpeg.assign(reinterpret_cast<const uint8_t*>(t.thumb), reinterpret_cast<const uint8_t*>(t.thumb) + t.tlength);
    return true;
}

void autoStretchArgb(const std::vector<float>& rgb, int w, int h, std::vector<uint32_t>& argb) {
    std::vector<float> lum;
    for (size_t i = 0; i < rgb.size(); i += 3 * 37) lum.push_back(0.2126f * rgb[i] + 0.7152f * rgb[i + 1] + 0.0722f * rgb[i + 2]);
    auto pct = [&](float p) {
        auto it = lum.begin() + static_cast<long>(p * (lum.size() - 1));
        std::nth_element(lum.begin(), it, lum.end());
        return *it;
    };
    const float black = std::max(0.0f, pct(0.05f) * 0.6f);
    const float gain = std::clamp(0.10f / std::max(pct(0.5f) - black, 0.001f), 1.0f, 40.0f);
    const float norm4 = 1.0f / std::asinh(4.0f);
    argb.resize(static_cast<size_t>(w) * h);
    parallelForRows(h, [&](int y0, int y1) {
        for (size_t i = static_cast<size_t>(y0) * w; i < static_cast<size_t>(y1) * w; ++i) {
            uint32_t px = 0xFF000000u;
            for (int c = 0; c < 3; ++c) {
                const float v = std::min(1.0f, std::asinh(std::max(0.0f, rgb[i * 3 + c] - black) * gain * 4.0f) * norm4);
                px |= static_cast<uint32_t>(std::pow(v, 1.0f / 2.2f) * 255.0f + 0.5f) << (16 - 8 * c);
            }
            argb[i] = px;
        }
    });
}

void renderFramePreview(const Frame& frame, int maxDim, std::vector<uint32_t>& argb, int& outW, int& outH) {
    const int longest = std::max(frame.width, frame.height);
    const int box = std::max(1, (longest + maxDim - 1) / std::max(1, maxDim));
    outW = std::max(1, frame.width / box);
    outH = std::max(1, frame.height / box);
    std::vector<float> small(static_cast<size_t>(outW) * outH * 3);
    const float norm = 1.0f / static_cast<float>(box * box);
    parallelForRows(outH, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* d = &small[static_cast<size_t>(y) * outW * 3];
            for (int sy = 0; sy < box; ++sy) {
                const uint16_t* s = &frame.rgb[(static_cast<size_t>(y) * box + sy) * frame.width * 3];
                for (int x = 0; x < outW; ++x) {
                    for (int sx = 0; sx < box; ++sx, s += 3) {
                        d[x * 3] += s[0];
                        d[x * 3 + 1] += s[1];
                        d[x * 3 + 2] += s[2];
                    }
                }
            }
            for (int i = 0; i < outW * 3; ++i) d[i] = (d[i] * norm - kCodeZero) * kCodeToLinear;
        }
    });

    autoStretchArgb(small, outW, outH, argb);
}

} // namespace darksky
