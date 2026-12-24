// Behavioural tests of the stacking engine on small synthetic frames whose right answer is known.
#include "astro_editor.h"
#include "parallel_pool.h"
#include "raw_decoder.h"
#include "stack_accumulator.h"
#include "star_align.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <thread>

using namespace darksky;
namespace fs = std::filesystem;

static int gFailures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::printf("  FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++gFailures; \
        } \
    } while (0)

static std::string freshDir(const char* name) {
    const fs::path p = fs::temp_directory_path() / (std::string("darksky_") + name);
    fs::remove_all(p);
    fs::create_directories(p);
    return p.string();
}

static uint16_t toCode(float v) { return static_cast<uint16_t>(std::clamp(v * kLinearToCode + kCodeZero + 0.5f, 0.0f, 65535.0f)); }
static float toLinear(uint16_t c) { return (c - kCodeZero) * kCodeToLinear; }

static Frame flatFrame(int w, int h, float level, float noise, int seed) {
    Frame f;
    f.allocate(w, h);
    std::mt19937 rng(seed);
    std::normal_distribution<float> n(level, noise);
    for (size_t i = 0; i < f.rgb.size(); ++i) f.rgb[i] = toCode(noise > 0 ? n(rng) : level);
    return f;
}

static void addLight(Frame& f, int x, int y, float v) {
    for (int c = 0; c < 3; ++c) {
        uint16_t& p = f.rgb[(static_cast<size_t>(y) * f.width + x) * 3 + c];
        p = toCode(toLinear(p) + v);
    }
}

static std::vector<float> readStack(const std::string& dir) {
    std::ifstream f(dir + "/stacked_linear.bin", std::ios::binary);
    int32_t dims[2] = {0, 0};
    f.read(reinterpret_cast<char*>(dims), sizeof dims);
    std::vector<float> v(static_cast<size_t>(dims[0]) * dims[1] * 3);
    f.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
    return v;
}

constexpr float kSky[3] = {0.03f, 0.03f, 0.03f};

// --- Tests ---

static void poolSurvivesOverlappingCallers() {
    std::atomic<long> sum{0};
    auto hammer = [&] {
        for (int r = 0; r < 5000; ++r) {
            std::vector<int> v(400, 1);
            parallelForRows(400, [&](int a, int b) {
                long s = 0;
                for (int i = a; i < b; ++i) s += v[i];
                sum += s;
            });
        }
    };
    std::thread other(hammer);
    hammer();
    other.join();
    CHECK(sum == 2L * 5000 * 400);
}

// A rotated star field over a sloping sky must align to a small fraction of a pixel.
static void starsAlignOnUnevenSky() {
    const int W = 2000, H = 1400;
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> ux(-80, W + 80), uy(-80, H + 80), mag(0, 1);
    struct S { float x, y, f; };
    std::vector<S> stars;
    for (int i = 0; i < 900; ++i) stars.push_back({ux(rng), uy(rng), 0.03f * std::pow(mag(rng) + 0.02f, -0.9f)});
    const double a = 0.012, tx = 7.3, ty = -4.6;
    auto render = [&](bool moved, int seed) {
        std::vector<float> img(static_cast<size_t>(W) * H);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) img[static_cast<size_t>(y) * W + x] = 0.012f + 0.03f * y / H;
        for (const S& s : stars) {
            const double x = moved ? std::cos(a) * s.x - std::sin(a) * s.y + tx : s.x;
            const double y = moved ? std::sin(a) * s.x + std::cos(a) * s.y + ty : s.y;
            for (int py = static_cast<int>(y) - 5; py <= static_cast<int>(y) + 6; ++py) for (int px = static_cast<int>(x) - 5; px <= static_cast<int>(x) + 6; ++px) {
                if (px < 0 || py < 0 || px >= W || py >= H) continue;
                img[static_cast<size_t>(py) * W + px] += s.f * std::exp(-0.5 * ((px - x) * (px - x) + (py - y) * (py - y)) / (1.1 * 1.1));
            }
        }
        Frame f = flatFrame(W, H, 0, 0, 0);
        std::mt19937 r(seed);
        std::normal_distribution<float> n(0, 0.0012f);
        for (size_t i = 0; i < img.size(); ++i) for (int c = 0; c < 3; ++c) f.rgb[i * 3 + c] = toCode(std::min(1.0f, img[i] + n(r)));
        return f;
    };
    std::vector<Star> ref, moved;
    FrameQuality q;
    QualityThresholds limits;
    limits.maxFwhm = 8.0f; // limits are for a frame 4000 px wide; this one is half that
    detectStarsAndQuality(render(false, 1), nullptr, limits, ref, q);
    CHECK(q.rejectReason == RejectReason::OK);
    const float fwhmHere = q.medianFwhm * W / 4000.0f;
    CHECK(std::fabs(fwhmHere - 1.1f * 2.3548f) < 0.15f); // true width despite the gradient
    CHECK(q.medianEccentricity < 0.35f);
    detectStarsAndQuality(render(true, 2), nullptr, limits, moved, q);
    const Homography h = alignStars(ref, moved, AlignmentModel::HOMOGRAPHY, W, H);
    CHECK(h.valid);
    double worst = 0;
    for (double y : {50.0, 700.0, 1350.0}) for (double x : {50.0, 1000.0, 1950.0}) {
        double ox, oy;
        h.apply(std::cos(a) * x - std::sin(a) * y + tx, std::sin(a) * x + std::cos(a) * y + ty, ox, oy);
        worst = std::max(worst, std::hypot(ox - x, oy - y));
    }
    std::printf("  worst alignment error %.3f px\n", worst);
    CHECK(worst < 0.15);

    // An unrelated star field must be refused, not forced to fit
    std::vector<Star> other = ref;
    for (Star& s : other) { s.x = ux(rng); s.y = uy(rng); }
    CHECK(!alignStars(ref, other, AlignmentModel::HOMOGRAPHY, W, H).valid);
}

static void satellitesAreRemovedFromShortSequences() {
    const int W = 320, H = 240;
    const std::string dir = freshDir("satellite");
    for (int n : {4, 5, 6, 8, 12}) {
        std::vector<Frame> frames;
        for (int k = 0; k < n; ++k) frames.push_back(flatFrame(W, H, 0.03f, 0.003f, k));
        for (int x = 20; x < 300; ++x) addLight(frames[1], x, 100, 0.12f);
        StackAccumulator acc;
        CHECK(acc.initOrResume(dir, W, H, StackMode::SKY_ONLY, true, false));
        acc.setReferenceSky(kSky);
        for (const Frame& f : frames) CHECK(acc.accumulatePass1(f, Homography::identity(), kSky));
        CHECK(acc.beginPass2());
        for (const Frame& f : frames) CHECK(acc.accumulatePass2(f, Homography::identity(), kSky, 2.5f));
        CHECK(acc.finalizeToFile());
        const std::vector<float> s = readStack(dir);
        double trail = 0, clean = 0, var = 0;
        for (int x = 20; x < 300; ++x) { trail += s[(100 * W + x) * 3 + 1]; clean += s[(60 * W + x) * 3 + 1]; }
        for (int y = 120; y < 230; ++y) for (int x = 5; x < 315; ++x) { const double d = s[(y * W + x) * 3 + 1] - 0.03; var += d * d; }
        const double left = (trail - clean) / 280, noise = std::sqrt(var / (110 * 310)), ideal = 0.003 / std::sqrt(n);
        std::printf("  %2d frames: %.1f%% of the trail left, noise %.0f%% above ideal\n", n, 100 * left / (0.12 / n), 100 * (noise / ideal - 1));
        CHECK(left < 0.02 * 0.12 / n);
        CHECK(noise < ideal * 1.12); // and good data is not thrown away
    }
}

static void resumeGivesTheSameStack() {
    const int W = 320, H = 240;
    std::vector<Frame> frames;
    for (int k = 0; k < 8; ++k) frames.push_back(flatFrame(W, H, 0.03f, 0.003f, 50 + k));
    MaskMap mask;
    mask.width = mask.height = 8;
    mask.v.assign(64, 255);
    std::fill(mask.v.begin() + 48, mask.v.end(), 0);
    Homography shift = Homography::identity();
    shift.m[2] = 1.3;
    shift.m[5] = -0.7;
    auto pose = [&](int k) { return k % 2 ? shift : Homography::identity(); };

    auto run = [&](const std::string& dir, bool killed) {
        auto open = [&](bool resume) {
            auto a = std::make_unique<StackAccumulator>();
            CHECK(a->initOrResume(dir, W, H, StackMode::FREEZE_GROUND, true, resume));
            a->setSkyMask(mask, 12);
            return a;
        };
        auto acc = open(false);
        acc->setReferenceSky(kSky);
        for (int k = 0; k < 8; ++k) {
            acc->accumulatePass1(frames[k], pose(k), kSky);
            if (killed && k == 4) {
                CHECK(acc->writeCheckpoint("five frames"));
                acc->accumulatePass1(frames[5], pose(5), kSky); // work after the checkpoint is lost with the process
                acc = open(true);
                CHECK(StackAccumulator::readCheckpointState(dir) == "five frames");
            }
        }
        CHECK(acc->writeCheckpoint("pass 1"));
        CHECK(acc->beginPass2());
        for (int k = 0; k < 8; ++k) {
            acc->accumulatePass2(frames[k], pose(k), kSky, 2.5f);
            if (killed && k == 2) {
                CHECK(acc->writeCheckpoint("three frames"));
                acc = open(true);
                CHECK(acc->inPass2());
                CHECK(StackAccumulator::readCheckpointState(dir) == "three frames");
            }
        }
        CHECK(acc->finalizeToFile());
        return readStack(dir);
    };
    const std::string b = freshDir("killed");
    CHECK(run(freshDir("straight"), false) == run(b, true));

    // A damaged checkpoint is refused rather than read as zeros
    fs::remove(b + "/pass2.ckpt");
    fs::resize_file(b + "/pass1.ckpt", 5000);
    StackAccumulator acc;
    CHECK(!acc.initOrResume(b, W, H, StackMode::FREEZE_GROUND, true, true));
}

static void darksAndDriftCancelExactly() {
    const int W = 320, H = 240;
    const std::string dir = freshDir("darks");
    StackAccumulator acc;
    acc.initOrResume(dir, W, H, StackMode::SKY_ONLY, false, false);
    Frame dark = flatFrame(W, H, 0.004f, 0, 0), light = flatFrame(W, H, 0.03f, 0, 0);
    addLight(dark, 40, 40, 0.2f); // a hot pixel, present in both
    addLight(light, 40, 40, 0.2f);
    for (int k = 0; k < 3; ++k) acc.accumulateDark(dark);
    CHECK(acc.finalizeMasterDark());
    acc.applyDark(light);
    const float s0[3] = {0.026f, 0.026f, 0.026f}, s1[3] = {0.036f, 0.036f, 0.036f};
    acc.setReferenceSky(s0);
    acc.accumulatePass1(light, Homography::identity(), s0);
    acc.accumulatePass1(flatFrame(W, H, 0.036f, 0, 0), Homography::identity(), s1); // sky brightened between frames
    acc.finalizeToFile();
    const std::vector<float> s = readStack(dir);
    const auto [lo, hi] = std::minmax_element(s.begin(), s.end());
    CHECK(std::fabs(*lo - 0.026f) < 5e-5f && std::fabs(*hi - 0.026f) < 5e-5f); // edges included
}

static void trailsKeepTheBrightestValue() {
    const int W = 200, H = 100;
    const std::string dir = freshDir("trails");
    StackAccumulator acc;
    acc.initOrResume(dir, W, H, StackMode::STAR_TRAILS, true, false);
    for (int k = 0; k < 5; ++k) {
        Frame f = flatFrame(W, H, 0.01f, 0, 0);
        addLight(f, 50 + k, 50, 0.5f);
        acc.accumulatePass1(f, Homography::identity(), nullptr);
    }
    CHECK(!acc.beginPass2());
    acc.finalizeToFile();
    const std::vector<float> s = readStack(dir);
    for (int k = 0; k < 5; ++k) CHECK(s[(50 * W + 50 + k) * 3] > 0.5f);
    CHECK(s[(50 * W + 60) * 3] < 0.011f);
}

static void horizonIsFoundOnlyWhenThereIsOne() {
    const int W = 1200, H = 800;
    Frame f = flatFrame(W, H, 0.03f, 0.002f, 3);
    MaskMap m;
    CHECK(!detectSkyMask(f, 512, m));
    auto ridge = [](int x) { return 560 + static_cast<int>(60 * std::sin(x / 120.0)); };
    for (int x = 0; x < W; ++x) for (int y = ridge(x); y < H; ++y) addLight(f, x, y, -0.025f);
    CHECK(detectSkyMask(f, 512, m));
    int worst = 0;
    for (int x = 0; x < m.width; ++x) {
        int y = 0;
        while (y < m.height && m.v[static_cast<size_t>(y) * m.width + x]) ++y;
        worst = std::max(worst, std::abs(y * H / m.height - ridge(x * W / m.width)));
    }
    std::printf("  horizon within %d px\n", worst);
    CHECK(worst <= 8);
}

static void editorViewsAgree() {
    const int W = 641, H = 483;
    const std::string dir = freshDir("editor");
    StackAccumulator acc;
    acc.initOrResume(dir, W, H, StackMode::SKY_ONLY, false, false);
    acc.accumulatePass1(flatFrame(W, H, 0.03f, 0.002f, 9), Homography::identity(), nullptr);
    acc.finalizeToFile();
    AstroEditor e;
    CHECK(!e.open(dir + "/missing", 320));
    CHECK(e.open(dir, 320));
    const EditParams p = e.autoParams();
    std::vector<uint8_t> whole(static_cast<size_t>(W) * H * 4), part(200 * 100 * 4), proxy(static_cast<size_t>(e.proxyWidth()) * e.proxyHeight() * 4);
    std::vector<int32_t> hist(1024);
    CHECK(e.renderProxy(p, proxy.data(), static_cast<size_t>(e.proxyWidth()) * 4, hist.data()));
    CHECK(e.exportRgba(p, whole.data(), static_cast<size_t>(W) * 4, nullptr));
    CHECK(e.renderRegion(p, 123, 77, 200, 100, 1, part.data(), 200 * 4));
    double diff = 0;
    for (int y = 0; y < 100; ++y) for (int x = 0; x < 200; ++x) diff += std::abs(part[(y * 200 + x) * 4 + 1] - whole[((77 + y) * W + 123 + x) * 4 + 1]);
    std::printf("  1:1 view differs from export by %.2f levels\n", diff / 20000);
    CHECK(diff / 20000 < 1.0); // dithering only
    CHECK(!e.renderRegion(p, 600, 0, 100, 50, 1, part.data(), 200 * 4)); // reaches past the edge
    CHECK(e.exportTiff16(p, dir + "/out.tiff", nullptr));
    CHECK(fs::file_size(dir + "/out.tiff") > static_cast<size_t>(W) * H * 6);
}

static void brokenFilesAreReported() {
    Frame f;
    WhiteBalance wb;
    std::string err;
    std::vector<uint8_t> junk(4096, 0);
    CHECK(!decodeRawBuffer(junk.data(), junk.size(), DecodeOptions{}, f, wb, err));
    CHECK(!err.empty());
    CHECK(!decodeRawFd(-1, DecodeOptions{}, f, wb, err));
    std::vector<uint8_t> jpeg;
    CHECK(!extractThumbnailFd(-1, jpeg));
}

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"thread pool survives overlapping callers", poolSurvivesOverlappingCallers},
        {"stars align on an uneven sky", starsAlignOnUnevenSky},
        {"satellites are removed from short sequences", satellitesAreRemovedFromShortSequences},
        {"resuming gives the same stack", resumeGivesTheSameStack},
        {"darks and brightness drift cancel exactly", darksAndDriftCancelExactly},
        {"star trails keep the brightest value", trailsKeepTheBrightestValue},
        {"horizon is found only when there is one", horizonIsFoundOnlyWhenThereIsOne},
        {"editor views agree", editorViewsAgree},
        {"broken files are reported", brokenFilesAreReported},
    };
    for (const auto& [name, run] : tests) {
        std::printf("%s\n", name);
        run();
    }
    std::printf(gFailures ? "\n%d checks FAILED\n" : "\nAll tests passed\n", gFailures);
    return gFailures ? 1 : 0;
}
