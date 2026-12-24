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
    for (int k = 0; k < 3; ++k) acc.accumulateCalibration(dark);
    CHECK(acc.finalizeMasterDark());
    acc.calibrate(light);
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
    CHECK(e.exportRgba(p, 0, whole.data(), W, H, static_cast<size_t>(W) * 4, dir, nullptr));
    CHECK(e.renderRegion(p, 123, 77, 200, 100, 1, part.data(), 200 * 4));
    double diff = 0;
    for (int y = 0; y < 100; ++y) for (int x = 0; x < 200; ++x) diff += std::abs(part[(y * 200 + x) * 4 + 1] - whole[((77 + y) * W + 123 + x) * 4 + 1]);
    std::printf("  1:1 view differs from export by %.2f levels\n", diff / 20000);
    CHECK(diff / 20000 < 1.0); // dithering only
    CHECK(!e.renderRegion(p, 600, 0, 100, 50, 1, part.data(), 200 * 4)); // reaches past the edge
    CHECK(e.exportTiff16(p, 0, dir + "/out.tiff", dir, nullptr));
    CHECK(fs::file_size(dir + "/out.tiff") > static_cast<size_t>(W) * H * 6);
}

static void flatsRemoveFalloffAndColour() {
    const int W = 320, H = 240;
    const std::string dir = freshDir("flats");
    auto lens = [&](int x, int y) { const float dx = (x - W / 2) / 200.0f, dy = (y - H / 2) / 200.0f; return 1.0f - 0.45f * (dx * dx + dy * dy); };
    auto shot = [&](float r, float g, float b) {
        Frame f;
        f.allocate(W, H);
        const float c[3] = {r, g, b};
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) for (int k = 0; k < 3; ++k) f.rgb[(static_cast<size_t>(y) * W + x) * 3 + k] = toCode(c[k] * lens(x, y));
        return f;
    };
    StackAccumulator acc;
    acc.initOrResume(dir, W, H, StackMode::SKY_ONLY, false, false);
    for (int k = 0; k < 2; ++k) acc.accumulateCalibration(shot(0.6f, 0.5f, 0.3f)); // a warm lamp
    CHECK(acc.finalizeMasterFlat());
    Frame light = shot(0.02f, 0.03f, 0.04f);
    acc.calibrate(light);
    const float want[3] = {0.02f, 0.03f, 0.04f};
    float worst = 0;
    for (size_t i = 0; i < light.rgb.size(); ++i) worst = std::max(worst, std::fabs(toLinear(light.rgb[i]) - want[i % 3]) / want[i % 3]);
    std::printf("  brightness even to %.2f%%\n", worst * 100);
    CHECK(worst < 0.005f);
    for (int k = 0; k < 2; ++k) acc.accumulateCalibration(shot(0.001f, 0.001f, 0.001f));
    CHECK(!acc.finalizeMasterFlat()); // underexposed flats would only add noise
}

static void writeStack(const std::string& dir, int w, int h, const std::vector<float>& rgb) {
    std::ofstream f(dir + "/stacked_linear.bin", std::ios::binary);
    const int32_t dims[2] = {w, h};
    f.write(reinterpret_cast<const char*>(dims), sizeof dims);
    f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size() * 4));
}

// Everything off: the export is the stack with an sRGB curve on it.
static EditParams plain() {
    EditParams p;
    p.asinhStretch = p.highlightProtect = p.lightPollution = p.nebulaHazeBoost = p.deconvStrength = p.starReduction = p.autoNeutralizeBg = p.scnrGreen = p.chromaDenoise = p.lumaDenoise = 0.0f;
    p.saturation = 1.0f;
    return p;
}

struct Picture {
    int w = 0, h = 0;
    std::vector<uint16_t> v;
    float lin(int x, int y, int c) const { // back to linear light
        const float s = v[(static_cast<size_t>(y) * w + x) * 3 + c] / 65535.0f;
        return s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
    }
};
static Picture exported(AstroEditor& e, const EditParams& p, const std::string& dir, int longEdge = 0) {
    Picture out;
    AstroEditor::exportSize(Geometry::of(p.clean(), e.fullWidth(), e.fullHeight()), longEdge, out.w, out.h);
    CHECK(e.exportTiff16(p, longEdge, dir + "/p.tiff", dir, nullptr));
    out.v.resize(static_cast<size_t>(out.w) * out.h * 3);
    std::ifstream f(dir + "/p.tiff", std::ios::binary);
    f.seekg(-static_cast<std::streamoff>(out.v.size() * 2), std::ios::end);
    f.read(reinterpret_cast<char*>(out.v.data()), static_cast<std::streamsize>(out.v.size() * 2));
    return out;
}

struct TestSky {
    int w = 1100, h = 900;
    std::vector<float> sky, picture;
    std::vector<Star> stars; // brightest first
};
static TestSky starrySky() {
    TestSky t;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(0, 1);
    std::normal_distribution<float> n(0, 1);
    t.sky.resize(static_cast<size_t>(t.w) * t.h * 3);
    for (int y = 0; y < t.h; ++y) for (int x = 0; x < t.w; ++x) for (int c = 0; c < 3; ++c) {
        t.sky[(static_cast<size_t>(y) * t.w + x) * 3 + c] = 0.02f + 0.012f * y / t.h + 0.008f * std::exp(-((x - 400.0f) * (x - 400.0f) + (y - 450.0f) * (y - 450.0f)) / 30000.0f) * (c == 0 ? 1.6f : 1.0f);
    }
    t.picture = t.sky;
    for (int i = 0; i < 600; ++i) {
        Star s;
        s.x = 20 + u(rng) * (t.w - 40);
        s.y = 20 + u(rng) * (t.h - 40);
        s.peak = 0.006f / std::pow(u(rng) + 0.004f, 0.9f);
        t.stars.push_back(s);
        for (int dy = -18; dy <= 18; ++dy) for (int dx = -18; dx <= 18; ++dx) {
            const int px = static_cast<int>(s.x) + dx, py = static_cast<int>(s.y) + dy;
            if (px < 0 || py < 0 || px >= t.w || py >= t.h) continue;
            const float r2 = (px - s.x) * (px - s.x) + (py - s.y) * (py - s.y);
            for (int c = 0; c < 3; ++c) t.picture[(static_cast<size_t>(py) * t.w + px) * 3 + c] += s.peak * std::pow(1.0f + r2 / 9.0f, -3.0f);
        }
    }
    for (float& v : t.picture) v = std::min(v, 1.0f) + 0.0004f * n(rng);
    std::sort(t.stars.begin(), t.stars.end(), [](const Star& a, const Star& b) { return a.peak > b.peak; });
    return t;
}

static void starsComeOffCleanly() {
    const TestSky t = starrySky();
    const std::string dir = freshDir("stars");
    writeStack(dir, t.w, t.h, t.picture);
    AstroEditor e;
    CHECK(e.open(dir, 550));
    const int found = e.starCount();
    std::printf("  %d of %zu stars listed\n", found, t.stars.size());
    CHECK(found > 500 && found < 640);

    EditParams p = plain();
    p.layer = 1;
    const Picture bare = exported(e, p, dir);
    double sum = 0;
    size_t n = 0;
    for (int y = 5; y < t.h - 5; y += 3) for (int x = 5; x < t.w - 5; x += 3, ++n) {
        float got = 0, want = 0; // 3 x 3, to see the light and not the grain
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) { got += bare.lin(x + dx, y + dy, 1); want += t.sky[(static_cast<size_t>(y + dy) * t.w + x + dx) * 3 + 1]; }
        sum += std::pow(got / want - 1.0, 2);
    }
    std::printf("  rebuilt sky is off by %.2f%% rms\n", 100 * std::sqrt(sum / n));
    CHECK(std::sqrt(sum / n) < 0.03);

    // Hiding faint stars takes the faint ones and leaves the bright ones as they were
    p.layer = 0;
    const Picture all = exported(e, p, dir);
    p.starThin = 0.5f; // keeps about N^0.575
    const Picture few = exported(e, p, dir);
    auto height = [&](const Picture& q, const Star& s) { const int x = static_cast<int>(s.x + 0.5f), y = static_cast<int>(s.y + 0.5f); return q.lin(x, y, 1) - t.sky[(static_cast<size_t>(y) * t.w + x) * 3 + 1]; };
    for (int i = 0; i < 12; ++i) CHECK(height(few, t.stars[i]) > 0.9f * height(all, t.stars[i]));
    int left = 0;
    for (size_t i = 200; i < 500; ++i) left += height(few, t.stars[i]) > 0.3f * height(all, t.stars[i]);
    std::printf("  %d of 300 faint stars still visible\n", left);
    CHECK(left < 25); // a few sit on top of a bright one
}

static void healingRemovesATrail() {
    TestSky t = starrySky();
    for (int x = 100; x < 1000; ++x) for (int k = -1; k <= 1; ++k) for (int c = 0; c < 3; ++c) t.picture[(static_cast<size_t>(200 + x / 3 + k) * t.w + x) * 3 + c] += 0.05f;
    const std::string dir = freshDir("heal");
    writeStack(dir, t.w, t.h, t.picture);
    AstroEditor e;
    CHECK(e.open(dir, 550));
    EditParams p = plain();
    const float edge = static_cast<float>(t.w);
    p.heal.push_back({90 / edge, 230 / edge, 1010 / edge, (200 + 1010 / 3.0f) / edge, 5 / edge});
    const Picture q = exported(e, p, dir);
    float worst = 0;
    for (int x = 120; x < 980; ++x) worst = std::max(worst, std::fabs(q.lin(x, 200 + x / 3, 1) / t.sky[(static_cast<size_t>(200 + x / 3) * t.w + x) * 3 + 1] - 1.0f));
    std::printf("  what is left of a trail 2 to 3 times as bright as the sky: %.0f%%\n", worst * 100);
    CHECK(worst < 0.15f);
}

static void croppingAndTurningMovePixelsExactly() {
    const int W = 301, H = 203;
    std::vector<float> v(static_cast<size_t>(W) * H * 3);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        float* q = &v[(static_cast<size_t>(y) * W + x) * 3];
        q[0] = 0.1f + 0.8f * x / W;
        q[1] = 0.1f + 0.8f * y / H;
        q[2] = 0.3f + 0.2f * ((x * 7 + y * 13) % 5);
    }
    const std::string dir = freshDir("turn");
    writeStack(dir, W, H, v);
    AstroEditor e;
    CHECK(e.open(dir, 150));
    const Picture base = exported(e, plain(), dir);
    auto same = [&](const Picture& p, int x, int y, int sx, int sy) {
        for (int c = 0; c < 3; ++c) if (std::abs(p.v[(static_cast<size_t>(y) * p.w + x) * 3 + c] - base.v[(static_cast<size_t>(sy) * W + sx) * 3 + c]) > 1) return false;
        return true;
    };
    int bad = 0;
    for (int turns = 0; turns < 4; ++turns) for (int mirror = 0; mirror < 2; ++mirror) {
        EditParams p = plain();
        p.rotate90 = static_cast<float>(turns);
        p.flipH = static_cast<float>(mirror);
        const Picture q = exported(e, p, dir);
        CHECK(q.w == (turns % 2 ? H : W) && q.h == (turns % 2 ? W : H));
        for (int y = 0; y < q.h; y += 7) for (int x = 0; x < q.w; x += 5) {
            const int fx = mirror ? q.w - 1 - x : x; // undo the mirror, then the clockwise turns
            const int sx[4] = {fx, y, W - 1 - fx, W - 1 - y}, sy[4] = {y, H - 1 - fx, H - 1 - y, fx};
            bad += !same(q, x, y, sx[turns], sy[turns]);
        }
    }
    CHECK(bad == 0);
    EditParams p = plain();
    p.cropLeft = 0.25f; p.cropTop = 0.1f; p.cropRight = 0.75f; p.cropBottom = 0.6f;
    Picture q = exported(e, p, dir);
    const int ox = 75, oy = 20;
    for (int y = 0; y < q.h; y += 3) for (int x = 0; x < q.w; x += 3) bad += !same(q, x, y, x + ox, y + oy);
    CHECK(bad == 0);
    p.straighten = 7;
    q = exported(e, p, dir, 80);
    CHECK(std::max(q.w, q.h) == 80);
    CHECK(*std::min_element(q.v.begin(), q.v.end()) > 0); // no empty corners
}

static void badStacksAndSettingsAreRefused() {
    const std::string dir = freshDir("bad");
    AstroEditor e;
    auto put = [&](int32_t w, int32_t h, size_t floats) {
        std::ofstream f(dir + "/stacked_linear.bin", std::ios::binary);
        const int32_t d[2] = {w, h};
        f.write(reinterpret_cast<const char*>(d), 8);
        const std::vector<float> z(floats, 0.1f);
        f.write(reinterpret_cast<const char*>(z.data()), static_cast<std::streamsize>(floats * 4));
    };
    put(1000, 1000, 50); CHECK(!e.open(dir, 500));        // cut short
    put(-5, 100, 5000); CHECK(!e.open(dir, 500));
    put(0x7FFFFFFF, 0x7FFFFFFF, 5000); CHECK(!e.open(dir, 500)); // size overflows
    put(64, 48, 64 * 48 * 3);
    { std::fstream f(dir + "/stacked_linear.bin", std::ios::in | std::ios::out | std::ios::binary); f.seekp(5000); const uint32_t nan = 0x7FC00000u; f.write(reinterpret_cast<const char*>(&nan), 4); }
    CHECK(!e.open(dir, 500)); // one pixel that is not a number
    put(64, 48, 64 * 48 * 3);
    { std::ofstream m(dir + "/sky_mask.map", std::ios::binary); const int32_t d[2] = {20000, 20000}; m.write(reinterpret_cast<const char*>(d), 8); }
    CHECK(e.open(dir, 500)); // the mask is ignored, the stack is fine
    EditParams p = e.autoParams();
    p.starThin = 50; p.deconvRadius = -3; p.deconvIterations = 1e6f; p.vignette = 1e9f; p.cropLeft = 2; p.cropRight = -1; p.rotate90 = 1e6f; p.spikeLength = 1e4f; p.starSpikes = 1e4f;
    p.heal.push_back({1.4f, -0.4f, -0.4f, 1.4f, 0.02f});
    std::vector<uint8_t> px(static_cast<size_t>(e.proxyWidth()) * e.proxyHeight() * 4);
    CHECK(e.renderProxy(p, px.data(), static_cast<size_t>(e.proxyWidth()) * 4, nullptr)); // nonsense in, some picture out, no crash
    exported(e, p, dir);
}

static void fitsHoldsTheStackItself() {
    const int W = 50, H = 40;
    std::vector<float> v(static_cast<size_t>(W) * H * 3);
    for (size_t i = 0; i < v.size(); ++i) v[i] = 0.001f * static_cast<float>(i % 977);
    const std::string dir = freshDir("fits");
    writeStack(dir, W, H, v);
    AstroEditor e;
    CHECK(e.open(dir, 100) && e.exportFits(dir + "/s.fits"));
    std::ifstream f(dir + "/s.fits", std::ios::binary);
    const std::string b((std::istreambuf_iterator<char>(f)), {});
    CHECK(b.size() % 2880 == 0 && b.compare(0, 30, "SIMPLE  =                    T") == 0);
    auto at = [&](int x, int y, int c) {
        const auto* q = reinterpret_cast<const unsigned char*>(b.data()) + 2880 + ((static_cast<size_t>(c) * H + y) * W + x) * 4;
        const uint32_t u = static_cast<uint32_t>(q[0]) << 24 | q[1] << 16 | q[2] << 8 | q[3];
        float r;
        std::memcpy(&r, &u, 4);
        return r;
    };
    for (int c = 0; c < 3; ++c) CHECK(at(17, 23, c) == v[(23 * W + 17) * 3 + c]);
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

static std::vector<uint8_t> netFile() {
    std::ifstream f(SKY_NET_FILE, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static void damagedNetworksAreRefused() {
    const std::vector<uint8_t> good = netFile();
    CHECK(good.size() > 100000);
    CHECK(SkyNet::parse(good.data(), good.size()) != nullptr);
    CHECK(SkyNet::parse(nullptr, 0) == nullptr);
    for (size_t n : {size_t{0}, size_t{3}, size_t{8}, size_t{15}, size_t{20}, size_t{1000}, good.size() / 2, good.size() - 1}) CHECK(SkyNet::parse(good.data(), n) == nullptr);
    std::vector<uint8_t> bad = good;
    bad.push_back(0);
    CHECK(SkyNet::parse(bad.data(), bad.size()) == nullptr);
    for (size_t at : {0, 4, 8, 12, 16}) { // signature, layer count, first layer's shape
        bad = good;
        bad[at] ^= 0x41;
        CHECK(SkyNet::parse(bad.data(), bad.size()) == nullptr);
    }
    bad = good;
    bad[good.size() - 1] = 0x7C; // an infinity
    bad[good.size() - 2] = 0;
    CHECK(SkyNet::parse(bad.data(), bad.size()) == nullptr);
}

static void theNetworkIsOptionalAndWorks() {
    const TestSky t = starrySky();
    const std::string dir = freshDir("ai");
    writeStack(dir, t.w, t.h, t.picture);
    AstroEditor e;
    CHECK(e.open(dir, 550));
    EditParams p = plain();
    p.layer = 1;
    const Picture usual = exported(e, p, dir);
    p.aiStars = p.aiNoise = 1.0f;
    AstroEditor::setNet(nullptr);
    CHECK(exported(e, p, dir).v == usual.v); // no network: the settings change nothing

    const std::vector<uint8_t> file = netFile();
    AstroEditor::setNet(SkyNet::parse(file.data(), file.size()));
    CHECK(AstroEditor::hasNet());
    p.aiStars = p.aiNoise = 0.0f;
    CHECK(exported(e, p, dir).v == usual.v); // switched off: neither does having one

    auto error = [&](const Picture& q, int block) { // rms, relative to the true sky, of block x block averages
        double sum = 0;
        size_t n = 0;
        for (int y = 6; y + block < t.h - 6; y += 4) for (int x = 6; x + block < t.w - 6; x += 4, ++n) {
            float got = 0, want = 0;
            for (int dy = 0; dy < block; ++dy) for (int dx = 0; dx < block; ++dx) { got += q.lin(x + dx, y + dy, 1); want += t.sky[(static_cast<size_t>(y + dy) * t.w + x + dx) * 3 + 1]; }
            sum += std::pow(got / want - 1.0, 2);
        }
        return 100 * std::sqrt(sum / n);
    };
    p.aiStars = 1.0f;
    const Picture bare = exported(e, p, dir);
    p.aiNoise = p.lumaDenoise = p.chromaDenoise = 1.0f;
    const Picture clean = exported(e, p, dir);
    std::printf("  sky without stars, 3 x 3: usual off by %.2f%%, network %.2f%%; single pixels: %.2f%%, with its noise taken off %.2f%%\n", error(usual, 3), error(bare, 3), error(bare, 1), error(clean, 1));
    CHECK(error(bare, 3) < 3.0);
    CHECK(error(clean, 1) < 0.75 * error(bare, 1));

    // The whole picture and a cut-out of it must agree although they are worked out in different pieces
    p.layer = 0;
    const int x0 = 301, y0 = 211, w = 200, h = 160;
    std::vector<uint8_t> cut(static_cast<size_t>(w) * h * 4), other(static_cast<size_t>(w) * h * 4);
    CHECK(e.renderRegion(p, x0, y0, w, h, 1, cut.data(), w * 4));
    CHECK(e.renderRegion(p, x0 - 60, y0 - 40, w, h, 1, other.data(), w * 4));
    int most = 0;
    for (int y = 0; y < h - 40; ++y) for (int x = 0; x < w - 60; ++x) for (int c = 0; c < 3; ++c) {
        most = std::max(most, std::abs(cut[(static_cast<size_t>(y) * w + x) * 4 + c] - other[(static_cast<size_t>(y + 40) * w + x + 60) * 4 + c]));
    }
    std::printf("  the same spot from two cut-outs differs by at most %d of 255\n", most);
    CHECK(most <= 2);
    AstroEditor::setNet(nullptr);
}

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"thread pool survives overlapping callers", poolSurvivesOverlappingCallers},
        {"stars align on an uneven sky", starsAlignOnUnevenSky},
        {"satellites are removed from short sequences", satellitesAreRemovedFromShortSequences},
        {"resuming gives the same stack", resumeGivesTheSameStack},
        {"darks and brightness drift cancel exactly", darksAndDriftCancelExactly},
        {"flats remove falloff and colour", flatsRemoveFalloffAndColour},
        {"star trails keep the brightest value", trailsKeepTheBrightestValue},
        {"horizon is found only when there is one", horizonIsFoundOnlyWhenThereIsOne},
        {"editor views agree", editorViewsAgree},
        {"stars come off cleanly", starsComeOffCleanly},
        {"healing removes a trail", healingRemovesATrail},
        {"cropping and turning move pixels exactly", croppingAndTurningMovePixelsExactly},
        {"damaged networks are refused", damagedNetworksAreRefused},
        {"the network is optional and works", theNetworkIsOptionalAndWorks},
        {"bad stacks and settings are refused", badStacksAndSettingsAreRefused},
        {"FITS holds the stack itself", fitsHoldsTheStackItself},
        {"broken files are reported", brokenFilesAreReported},
    };
    for (const auto& [name, run] : tests) {
        std::printf("%s\n", name);
        run();
    }
    std::printf(gFailures ? "\n%d checks FAILED\n" : "\nAll tests passed\n", gFailures);
    return gFailures ? 1 : 0;
}
