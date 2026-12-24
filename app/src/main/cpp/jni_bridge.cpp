#include <jni.h>
#include <android/bitmap.h>
#include <android/log.h>

#include "astro_editor.h"
#include "image_types.h"
#include "parallel_pool.h"
#include "raw_decoder.h"
#include "stack_accumulator.h"
#include "star_align.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#define LOG_TAG "DarkSkyNative"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define JNI_FN(name) Java_com_darksky_stacker_nativeengine_NativeStackerEngine_##name

using namespace darksky;

namespace {

// The stack in progress. Its calibration (white balance, mask, master dark) is fixed before the first
// light is decoded; from then on decoders read it without locking while frames are being stacked, so
// decoding and stacking overlap. A decoder that outlives its session keeps it alive through the
// shared_ptr. The editor has separate state, so opening a finished stack never disturbs a running one.
struct StackSession {
    StackAccumulator accum;
    std::vector<Star> refStars;
    int refStarCount = 0;
    WhiteBalance wb;
};
std::mutex gStackMutex;
std::shared_ptr<StackSession> gStack;

std::shared_ptr<StackSession> currentSession() {
    std::lock_guard<std::mutex> lock(gStackMutex);
    return gStack;
}

std::mutex gEditorMutex;
AstroEditor gEditor;

// A decoded frame owned by Kotlin through an opaque handle between decode and stack.
struct DecodedFrame {
    Frame frame;
    std::vector<Star> stars;
    FrameQuality quality;
    WhiteBalance wb;
};
DecodedFrame* asFrame(jlong h) { return reinterpret_cast<DecodedFrame*>(static_cast<intptr_t>(h)); }

std::string toStd(JNIEnv* env, jstring s) {
    if (!s) return "";
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

// Runs fn, turning C++ exceptions (out of memory above all) into a Java exception instead of an abort.
template <typename R, typename Fn>
R guarded(JNIEnv* env, R fallback, Fn&& fn) {
    try {
        return fn();
    } catch (const std::bad_alloc&) {
        BlockPool::trim();
        if (jclass c = env->FindClass("java/lang/OutOfMemoryError")) env->ThrowNew(c, "Not enough memory for this resolution. Try 10 MP mode.");
    } catch (const std::exception& e) {
        LOGE("native error: %s", e.what());
        if (jclass c = env->FindClass("java/lang/IllegalStateException")) env->ThrowNew(c, e.what());
    }
    return fallback;
}

// The array holds every setting in the order of edit_params.def, then five numbers per healing stroke.
EditParams unpackParams(JNIEnv* env, jfloatArray arr) {
    EditParams p;
    const jsize n = arr ? env->GetArrayLength(arr) : 0;
    if (n < kEditCount) return p;
    std::vector<float> a(n);
    env->GetFloatArrayRegion(arr, 0, n, a.data());
#define X(name, value, least, most) p.name = a[kEdit_##name];
#include "edit_params.def"
#undef X
    for (jsize i = kEditCount; i + 5 <= n; i += 5) p.heal.push_back({a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4]});
    return p.clean();
}

jfloatArray packFloats(JNIEnv* env, const float* v, jsize n) {
    jfloatArray out = env->NewFloatArray(n);
    if (out) env->SetFloatArrayRegion(out, 0, n, v);
    return out;
}

jfloatArray packParams(JNIEnv* env, const EditParams& p) {
    const jfloat a[kEditCount] = {
#define X(name, value, least, most) p.name,
#include "edit_params.def"
#undef X
    };
    return packFloats(env, a, kEditCount);
}

// How far the running export is, and whether someone asked for it to stop. Read from other threads.
std::atomic<float> gExportProgress{0.0f};
std::atomic<bool> gExportCancel{false};
const AstroEditor::Progress kExportProgress = [](float f) {
    gExportProgress = f;
    return !gExportCancel;
};

QualityThresholds unpackThresholds(JNIEnv* env, jfloatArray arr) {
    QualityThresholds t;
    if (!arr || env->GetArrayLength(arr) < 5) return t;
    jfloat v[5];
    env->GetFloatArrayRegion(arr, 0, 5, v);
    t.minStars = static_cast<int>(v[0]);
    t.maxFwhm = v[1];
    t.maxEccentricity = v[2];
    t.maxSkyBackground = v[3];
    t.starDetectSigma = v[4];
    return t;
}

// Locks a bitmap's pixels for the lifetime of the object.
class LockedBitmap {
public:
    LockedBitmap(JNIEnv* env, jobject bitmap) : mEnv(env), mBitmap(bitmap) {
        if (!bitmap || AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS) return;
        if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return;
        void* p = nullptr;
        if (AndroidBitmap_lockPixels(env, bitmap, &p) == ANDROID_BITMAP_RESULT_SUCCESS) pixels = static_cast<uint8_t*>(p);
    }
    ~LockedBitmap() { if (pixels) AndroidBitmap_unlockPixels(mEnv, mBitmap); }
    LockedBitmap(const LockedBitmap&) = delete;
    LockedBitmap& operator=(const LockedBitmap&) = delete;
    AndroidBitmapInfo info{};
    uint8_t* pixels = nullptr;

private:
    JNIEnv* mEnv;
    jobject mBitmap;
};

bool bitmapToFrame(JNIEnv* env, jobject bitmap, Frame& out) {
    LockedBitmap bmp(env, bitmap);
    if (!bmp.pixels) return false;
    uint16_t lut[256];
    for (int i = 0; i < 256; ++i) {
        const float s = i / 255.0f;
        const float lin = s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
        lut[i] = static_cast<uint16_t>(std::min(65535.0f, lin * kLinearToCode + kCodeZero + 0.5f));
    }
    out.allocate(static_cast<int>(bmp.info.width), static_cast<int>(bmp.info.height));
    parallelForRows(out.height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint8_t* s = bmp.pixels + static_cast<size_t>(y) * bmp.info.stride;
            uint16_t* d = &out.rgb[static_cast<size_t>(y) * out.width * 3];
            for (int x = 0; x < out.width; ++x) for (int c = 0; c < 3; ++c) d[x * 3 + c] = lut[s[x * 4 + c]];
        }
    });
    return true;
}

jintArray argbToJava(JNIEnv* env, const std::vector<uint32_t>& argb, int w, int h, jintArray outDims) {
    const jint dims[2] = {w, h};
    env->SetIntArrayRegion(outDims, 0, 2, dims);
    jintArray res = env->NewIntArray(static_cast<jsize>(argb.size()));
    if (res) env->SetIntArrayRegion(res, 0, static_cast<jsize>(argb.size()), reinterpret_cast<const jint*>(argb.data()));
    return res;
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_FN(threadCountNative)(JNIEnv*, jobject) {
    return ParallelPool::instance().threadCount();
}

// --- Frames ---

// Decodes one light or dark frame (RAW from fd, or an already decoded bitmap when fd < 0), applies the
// session's white balance and master dark, and measures its stars. Returns a handle, or 0 on failure.
// Safe to call from several threads at once.
JNIEXPORT jlong JNICALL JNI_FN(decodeFrameNative)(JNIEnv* env, jobject, jint fd, jobject bitmap, jboolean halfSize, jboolean isDark, jfloatArray thresholds) {
    return guarded<jlong>(env, 0, [&]() -> jlong {
        auto d = std::make_unique<DecodedFrame>();
        const std::shared_ptr<StackSession> session = currentSession();
        if (fd >= 0) {
            DecodeOptions opt;
            opt.halfSize = halfSize == JNI_TRUE;
            if (session) opt.lockWb = session->wb;
            std::string err;
            if (!decodeRawFd(fd, opt, d->frame, d->wb, err)) {
                LOGE("decode failed: %s", err.c_str());
                return 0;
            }
        } else if (!bitmapToFrame(env, bitmap, d->frame)) {
            return 0;
        }
        if (!isDark) {
            if (session) session->accum.calibrate(d->frame);
            const MaskMap* mask = session ? &session->accum.maskGrid() : nullptr;
            detectStarsAndQuality(d->frame, mask, unpackThresholds(env, thresholds), d->stars, d->quality);
        }
        return static_cast<jlong>(reinterpret_cast<intptr_t>(d.release()));
    });
}

JNIEXPORT void JNICALL JNI_FN(freeFrameNative)(JNIEnv*, jobject, jlong handle) {
    delete asFrame(handle);
}

JNIEXPORT jintArray JNICALL JNI_FN(frameSizeNative)(JNIEnv* env, jobject, jlong handle) {
    const jint dims[2] = {asFrame(handle)->frame.width, asFrame(handle)->frame.height};
    jintArray out = env->NewIntArray(2);
    if (out) env->SetIntArrayRegion(out, 0, 2, dims);
    return out;
}

// [score, starCount, fwhm, eccentricity, skyBackground, rejectReason]
JNIEXPORT jfloatArray JNICALL JNI_FN(frameQualityNative)(JNIEnv* env, jobject, jlong handle) {
    const FrameQuality& q = asFrame(handle)->quality;
    const jfloat v[6] = {q.qualityScore, static_cast<float>(q.starCount), q.medianFwhm, q.medianEccentricity, q.skyBackground, static_cast<float>(q.rejectReason)};
    jfloatArray out = env->NewFloatArray(6);
    if (out) env->SetFloatArrayRegion(out, 0, 6, v);
    return out;
}

JNIEXPORT jintArray JNICALL JNI_FN(framePreviewNative)(JNIEnv* env, jobject, jlong handle, jint maxDim, jintArray outDims) {
    return guarded<jintArray>(env, nullptr, [&]() -> jintArray {
        std::vector<uint32_t> argb;
        int w = 0, h = 0;
        renderFramePreview(asFrame(handle)->frame, maxDim, argb, w, h);
        return argbToJava(env, argb, w, h, outDims);
    });
}

JNIEXPORT jbyteArray JNICALL JNI_FN(rawThumbnailNative)(JNIEnv* env, jobject, jint fd) {
    return guarded<jbyteArray>(env, nullptr, [&]() -> jbyteArray {
        std::vector<uint8_t> jpeg;
        if (!extractThumbnailFd(fd, jpeg)) return nullptr;
        jbyteArray out = env->NewByteArray(static_cast<jsize>(jpeg.size()));
        if (out) env->SetByteArrayRegion(out, 0, static_cast<jsize>(jpeg.size()), reinterpret_cast<const jbyte*>(jpeg.data()));
        return out;
    });
}

// Horizon from a decoded frame: a w x h grid of 0..1 (1 = sky), or null when the frame is all sky.
JNIEXPORT jfloatArray JNICALL JNI_FN(detectSkyMaskNative)(JNIEnv* env, jobject, jlong handle, jint gridLongEdge, jintArray outDims) {
    return guarded<jfloatArray>(env, nullptr, [&]() -> jfloatArray {
        MaskMap m;
        if (!detectSkyMask(asFrame(handle)->frame, gridLongEdge, m)) return nullptr;
        std::vector<float> f(m.v.size());
        for (size_t i = 0; i < f.size(); ++i) f[i] = m.v[i] * (1.0f / 255.0f);
        const jint dims[2] = {m.width, m.height};
        env->SetIntArrayRegion(outDims, 0, 2, dims);
        jfloatArray out = env->NewFloatArray(static_cast<jsize>(f.size()));
        if (out) env->SetFloatArrayRegion(out, 0, static_cast<jsize>(f.size()), f.data());
        return out;
    });
}

// --- Stacking session ---

JNIEXPORT jboolean JNICALL JNI_FN(initSessionNative)(JNIEnv* env, jobject, jstring workDir, jlong reference, jint stackMode, jboolean useSigmaClip, jboolean resume) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        const DecodedFrame* ref = asFrame(reference);
        std::lock_guard<std::mutex> lock(gStackMutex);
        gStack.reset();
        BlockPool::trim();
        auto s = std::make_shared<StackSession>();
        if (!s->accum.initOrResume(toStd(env, workDir), ref->frame.width, ref->frame.height, static_cast<StackMode>(stackMode), useSigmaClip == JNI_TRUE, resume == JNI_TRUE)) return JNI_FALSE;
        s->wb = ref->wb;
        gStack = std::move(s);
        return JNI_TRUE;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(setSkyMaskNative)(JNIEnv* env, jobject, jfloatArray mask01, jint w, jint h, jfloat featherPx) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        const jsize n = env->GetArrayLength(mask01);
        if (w <= 0 || h <= 0 || n < w * h) return JNI_FALSE;
        std::vector<float> f(n);
        env->GetFloatArrayRegion(mask01, 0, n, f.data());
        MaskMap m;
        m.width = w;
        m.height = h;
        m.v.resize(static_cast<size_t>(w) * h);
        for (size_t i = 0; i < m.v.size(); ++i) m.v[i] = static_cast<uint8_t>(std::min(1.0f, std::max(0.0f, f[i])) * 255.0f + 0.5f);
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.setSkyMask(m, featherPx) ? JNI_TRUE : JNI_FALSE;
    });
}

// Declares the frame all others align to. Re-measures it, because the mask and master dark may have
// arrived after it was decoded.
JNIEXPORT void JNICALL JNI_FN(setReferenceNative)(JNIEnv* env, jobject, jlong handle, jfloatArray thresholds, jboolean freshStack) {
    guarded<int>(env, 0, [&]() -> int {
        std::lock_guard<std::mutex> lock(gStackMutex);
        if (!gStack) return 0;
        DecodedFrame* d = asFrame(handle);
        gStack->accum.calibrate(d->frame);
        detectStarsAndQuality(d->frame, &gStack->accum.maskGrid(), unpackThresholds(env, thresholds), d->stars, d->quality);
        gStack->refStars = d->stars;
        gStack->refStarCount = d->quality.starCount;
        if (freshStack) gStack->accum.setReferenceSky(d->quality.skyRgb);
        return 0;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(addCalibrationNative)(JNIEnv* env, jobject, jlong handle) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.accumulateCalibration(asFrame(handle)->frame) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(finalizeMasterDarkNative)(JNIEnv* env, jobject) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.finalizeMasterDark() ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(finalizeMasterFlatNative)(JNIEnv* env, jobject) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.finalizeMasterFlat() ? JNI_TRUE : JNI_FALSE;
    });
}

// Aligns, judges and (if accepted) accumulates one decoded frame. overrideMode: -1 auto, 0 discard, 1 keep.
// outTransform gets the 3x3 alignment followed by the frame's sky level (r, g, b).
// Returns [starCount, fwhm, eccentricity, skyBackground, score, rejectReason, inliers, stacked].
JNIEXPORT jfloatArray JNICALL JNI_FN(stackFrameNative)(JNIEnv* env, jobject, jlong handle, jboolean isReference, jboolean autoDiscard, jint overrideMode, jint alignModel, jdoubleArray outTransform) {
    return guarded<jfloatArray>(env, nullptr, [&]() -> jfloatArray {
        std::lock_guard<std::mutex> lock(gStackMutex);
        if (!gStack) return nullptr;
        DecodedFrame* d = asFrame(handle);
        FrameQuality q = d->quality;
        Homography H = Homography::identity();
        const bool sized = d->frame.width == gStack->accum.width() && d->frame.height == gStack->accum.height();
        if (!sized) {
            H.valid = false;
            q.rejectReason = RejectReason::DECODE_ERROR;
        } else if (isReference) {
            H.inliers = static_cast<int>(d->stars.size());
            q.rejectReason = RejectReason::OK;
        } else {
            H = alignStars(gStack->refStars, d->stars, static_cast<AlignmentModel>(alignModel), d->frame.width, d->frame.height);
            if (!H.valid) {
                if (q.rejectReason == RejectReason::OK) q.rejectReason = RejectReason::ALIGN_FAILED;
            } else if (q.rejectReason == RejectReason::OK && q.starCount < gStack->refStarCount * 0.35f) {
                q.rejectReason = RejectReason::CLOUDY_OR_BRIGHT; // thin cloud: sky level looks fine, stars are missing
            }
        }
        bool stack = H.valid && overrideMode != 0;
        if (overrideMode < 0 && autoDiscard) stack = stack && q.rejectReason == RejectReason::OK;
        if (stack) stack = gStack->accum.accumulatePass1(d->frame, H, q.skyRgb);

        jdouble t[12];
        for (int i = 0; i < 9; ++i) t[i] = H.m[i];
        for (int i = 0; i < 3; ++i) t[9 + i] = q.skyRgb[i];
        env->SetDoubleArrayRegion(outTransform, 0, 12, t);
        const jfloat v[8] = {static_cast<float>(q.starCount), q.medianFwhm, q.medianEccentricity, q.skyBackground, q.qualityScore,
                             static_cast<float>(q.rejectReason), static_cast<float>(H.inliers), stack ? 1.0f : 0.0f};
        jfloatArray out = env->NewFloatArray(8);
        if (out) env->SetFloatArrayRegion(out, 0, 8, v);
        return out;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(beginPass2Native)(JNIEnv* env, jobject) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && (gStack->accum.inPass2() || gStack->accum.beginPass2()) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(stackFramePass2Native)(JNIEnv* env, jobject, jlong handle, jdoubleArray transform, jfloat kappa) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        jdouble t[12];
        env->GetDoubleArrayRegion(transform, 0, 12, t);
        Homography H;
        for (int i = 0; i < 9; ++i) H.m[i] = t[i];
        H.valid = true;
        const float sky[3] = {static_cast<float>(t[9]), static_cast<float>(t[10]), static_cast<float>(t[11])};
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.accumulatePass2(asFrame(handle)->frame, H, sky, kappa) ? JNI_TRUE : JNI_FALSE;
    });
}

// The state travels as bytes both ways: JNI strings use a modified UTF-8 that mangles emoji in names.
JNIEXPORT jboolean JNICALL JNI_FN(writeCheckpointNative)(JNIEnv* env, jobject, jbyteArray state) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::string s(static_cast<size_t>(env->GetArrayLength(state)), '\0');
        env->GetByteArrayRegion(state, 0, static_cast<jsize>(s.size()), reinterpret_cast<jbyte*>(s.data()));
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.writeCheckpoint(s) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jbyteArray JNICALL JNI_FN(readCheckpointStateNative)(JNIEnv* env, jobject, jstring workDir) {
    return guarded<jbyteArray>(env, nullptr, [&]() -> jbyteArray {
        const std::string s = StackAccumulator::readCheckpointState(toStd(env, workDir));
        if (s.empty()) return nullptr;
        jbyteArray out = env->NewByteArray(static_cast<jsize>(s.size()));
        if (out) env->SetByteArrayRegion(out, 0, static_cast<jsize>(s.size()), reinterpret_cast<const jbyte*>(s.data()));
        return out;
    });
}

JNIEXPORT jintArray JNICALL JNI_FN(liveViewNative)(JNIEnv* env, jobject, jint maxDim, jintArray outDims) {
    return guarded<jintArray>(env, nullptr, [&]() -> jintArray {
        std::vector<uint32_t> argb;
        int w = 0, h = 0;
        {
            std::lock_guard<std::mutex> lock(gStackMutex);
            if (!gStack || !gStack->accum.renderLive(maxDim, argb, w, h)) return nullptr;
        }
        return argbToJava(env, argb, w, h, outDims);
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(finalizeStackNative)(JNIEnv* env, jobject) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gStackMutex);
        return gStack && gStack->accum.finalizeToFile() ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT void JNICALL JNI_FN(closeSessionNative)(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gStackMutex);
    gStack.reset();
    BlockPool::trim();
}

JNIEXPORT jboolean JNICALL JNI_FN(saveFrameCacheNative)(JNIEnv* env, jobject, jlong handle, jstring path) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        const DecodedFrame* d = asFrame(handle);
        return saveFrameCache(toStd(env, path), d->frame, d->quality.skyRgb) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jlong JNICALL JNI_FN(loadFrameCacheNative)(JNIEnv* env, jobject, jstring path) {
    return guarded<jlong>(env, 0, [&]() -> jlong {
        auto d = std::make_unique<DecodedFrame>();
        if (!loadFrameCache(toStd(env, path), d->frame, d->quality.skyRgb)) return 0;
        return static_cast<jlong>(reinterpret_cast<intptr_t>(d.release()));
    });
}

// --- Editor ---

// Returns [proxyW, proxyH, fullW, fullH], or null when there is no finished stack in workDir.
// The network's weights. Refused when they are not exactly what the engine expects.
JNIEXPORT jboolean JNICALL JNI_FN(loadSkyNetNative)(JNIEnv* env, jobject, jbyteArray weights) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::vector<uint8_t> bytes(static_cast<size_t>(env->GetArrayLength(weights)));
        env->GetByteArrayRegion(weights, 0, static_cast<jsize>(bytes.size()), reinterpret_cast<jbyte*>(bytes.data()));
        AstroEditor::setNet(SkyNet::parse(bytes.data(), bytes.size()));
        return AstroEditor::hasNet() ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jintArray JNICALL JNI_FN(openEditorNative)(JNIEnv* env, jobject, jstring workDir, jint previewLongEdge) {
    return guarded<jintArray>(env, nullptr, [&]() -> jintArray {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        if (!gEditor.open(toStd(env, workDir), previewLongEdge)) return nullptr;
        const jint d[4] = {gEditor.proxyWidth(), gEditor.proxyHeight(), gEditor.fullWidth(), gEditor.fullHeight()};
        jintArray out = env->NewIntArray(4);
        if (out) env->SetIntArrayRegion(out, 0, 4, d);
        return out;
    });
}

JNIEXPORT void JNICALL JNI_FN(closeEditorNative)(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gEditorMutex);
    gEditor.close();
}

JNIEXPORT jfloatArray JNICALL JNI_FN(autoParamsNative)(JNIEnv* env, jobject) {
    return guarded<jfloatArray>(env, nullptr, [&]() -> jfloatArray {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        return gEditor.isOpen() ? packParams(env, gEditor.autoParams()) : nullptr;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(renderPreviewNative)(JNIEnv* env, jobject, jfloatArray params, jobject bitmap, jintArray outHist) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        LockedBitmap bmp(env, bitmap);
        if (!bmp.pixels || static_cast<int>(bmp.info.width) != gEditor.proxyWidth() || static_cast<int>(bmp.info.height) != gEditor.proxyHeight()) return JNI_FALSE;
        int32_t hist[1024];
        if (!gEditor.renderProxy(unpackParams(env, params), bmp.pixels, bmp.info.stride, outHist ? hist : nullptr)) return JNI_FALSE;
        if (outHist) env->SetIntArrayRegion(outHist, 0, 1024, hist);
        return JNI_TRUE;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(renderRegionNative)(JNIEnv* env, jobject, jfloatArray params, jint x, jint y, jint w, jint h, jint reduce, jobject bitmap) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        LockedBitmap bmp(env, bitmap);
        if (!bmp.pixels || reduce < 1 || w < 1 || h < 1 || static_cast<int>(bmp.info.width) < w / reduce || static_cast<int>(bmp.info.height) < h / reduce) return JNI_FALSE;
        return gEditor.renderRegion(unpackParams(env, params), x, y, w, h, reduce, bmp.pixels, bmp.info.stride) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jint JNICALL JNI_FN(starCountNative)(JNIEnv* env, jobject) {
    return guarded<jint>(env, 0, [&]() -> jint {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        return gEditor.isOpen() ? gEditor.starCount() : 0;
    });
}

// Red and blue gains, measured from the stars (radius <= 0) or from the sky around a point.
JNIEXPORT jfloatArray JNICALL JNI_FN(balanceNative)(JNIEnv* env, jobject, jfloatArray params, jfloat x, jfloat y, jfloat radius) {
    return guarded<jfloatArray>(env, nullptr, [&]() -> jfloatArray {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        float gain[2] = {1.0f, 1.0f};
        const bool ok = radius > 0.0f ? gEditor.balanceFromPoint(unpackParams(env, params), x, y, radius, gain[0], gain[1]) : gEditor.balanceFromStars(gain[0], gain[1]);
        return ok ? packFloats(env, gain, 2) : nullptr;
    });
}

// [width, height, m0..m5]: size of the cropped and turned picture and the map from its pixels to the stack's.
JNIEXPORT jdoubleArray JNICALL JNI_FN(geometryNative)(JNIEnv* env, jobject, jfloatArray params, jint width, jint height) {
    return guarded<jdoubleArray>(env, nullptr, [&]() -> jdoubleArray {
        const Geometry g = Geometry::of(unpackParams(env, params), std::max(1, width), std::max(1, height));
        const jdouble v[8] = {static_cast<double>(g.outW), static_cast<double>(g.outH), g.m[0], g.m[1], g.m[2], g.m[3], g.m[4], g.m[5]};
        jdoubleArray out = env->NewDoubleArray(8);
        if (out) env->SetDoubleArrayRegion(out, 0, 8, v);
        return out;
    });
}

JNIEXPORT jfloat JNICALL JNI_FN(exportProgressNative)(JNIEnv*, jobject) { return gExportProgress; }
JNIEXPORT void JNICALL JNI_FN(cancelExportNative)(JNIEnv*, jobject) { gExportCancel = true; }

JNIEXPORT jboolean JNICALL JNI_FN(exportTiffNative)(JNIEnv* env, jobject, jfloatArray params, jint longEdge, jstring path, jstring tmpDir) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        gExportCancel = false;
        gExportProgress = 0.0f;
        const bool ok = gEditor.exportTiff16(unpackParams(env, params), longEdge, toStd(env, path), toStd(env, tmpDir), kExportProgress);
        BlockPool::trim();
        return ok ? JNI_TRUE : JNI_FALSE;
    });
}

// The bitmap must have the size geometryNative and longEdge give.
JNIEXPORT jboolean JNICALL JNI_FN(exportBitmapNative)(JNIEnv* env, jobject, jfloatArray params, jint longEdge, jobject bitmap, jstring tmpDir) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        LockedBitmap bmp(env, bitmap);
        if (!bmp.pixels) return JNI_FALSE;
        gExportCancel = false;
        gExportProgress = 0.0f;
        const bool ok = gEditor.exportRgba(unpackParams(env, params), longEdge, bmp.pixels, static_cast<int>(bmp.info.width), static_cast<int>(bmp.info.height), bmp.info.stride, toStd(env, tmpDir), kExportProgress);
        BlockPool::trim();
        return ok ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jboolean JNICALL JNI_FN(exportFitsNative)(JNIEnv* env, jobject, jstring path) {
    return guarded<jboolean>(env, JNI_FALSE, [&]() -> jboolean {
        std::lock_guard<std::mutex> lock(gEditorMutex);
        return gEditor.exportFits(toStd(env, path)) ? JNI_TRUE : JNI_FALSE;
    });
}

} // extern "C"
