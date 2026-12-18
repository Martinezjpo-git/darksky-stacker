#include <jni.h>
#include <android/bitmap.h>
#include <android/log.h>

#include "astro_editor.h"
#include "image_types.h"
#include "parallel_pool.h"
#include "raw_decoder.h"
#include "stack_accumulator.h"
#include "star_align.h"
#include "vulkan_compute.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#define LOG_TAG "DarkSkyNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

using namespace darksky;

namespace {

struct EngineSession {
    DiskCheckpointAccumulator accum;
    std::vector<Star> refStars;
    ImageF32 previewLinear;
    std::string workDir;
};

std::mutex gSessionMutex;
std::unique_ptr<EngineSession> gSession;

std::string jstrToStd(JNIEnv* env, jstring s) {
    if (!s) return "";
    const char* chars = env->GetStringUTFChars(s, nullptr);
    std::string out(chars ? chars : "");
    env->ReleaseStringUTFChars(s, chars);
    return out;
}

EditParams unpackEditParams(const float* arr, int len) {
    EditParams p;
    if (!arr || len < 22) return p;
    p.exposure          = arr[0];
    p.blackPoint        = arr[1];
    p.asinhStretch      = arr[2];
    p.midtoneGamma      = arr[3];
    p.highlightProtect  = arr[4];
    p.contrast          = arr[5];
    p.lightPollution    = arr[6];
    p.lpGridSmoothness  = arr[7];
    p.nebulaHazeBoost   = arr[8];
    p.deconvStrength    = arr[9];
    p.deconvRadius      = arr[10];
    p.deconvEllipticity = arr[11];
    p.deconvAngleDeg    = arr[12];
    p.deconvIterations  = static_cast<int>(arr[13]);
    p.starReduction     = arr[14];
    p.autoNeutralizeBg  = arr[15] > 0.5f;
    p.temperature       = arr[16];
    p.tint              = arr[17];
    p.saturation        = arr[18];
    p.scnrGreen         = arr[19];
    p.chromaDenoise     = arr[20];
    p.lumaDenoise       = arr[21];
    return p;
}

void packEditParams(const EditParams& p, float* out) {
    out[0]  = p.exposure;
    out[1]  = p.blackPoint;
    out[2]  = p.asinhStretch;
    out[3]  = p.midtoneGamma;
    out[4]  = p.highlightProtect;
    out[5]  = p.contrast;
    out[6]  = p.lightPollution;
    out[7]  = p.lpGridSmoothness;
    out[8]  = p.nebulaHazeBoost;
    out[9]  = p.deconvStrength;
    out[10] = p.deconvRadius;
    out[11] = p.deconvEllipticity;
    out[12] = p.deconvAngleDeg;
    out[13] = static_cast<float>(p.deconvIterations);
    out[14] = p.starReduction;
    out[15] = p.autoNeutralizeBg ? 1.0f : 0.0f;
    out[16] = p.temperature;
    out[17] = p.tint;
    out[18] = p.saturation;
    out[19] = p.scnrGreen;
    out[20] = p.chromaDenoise;
    out[21] = p.lumaDenoise;
}

bool decodeRawOrFail(int fd, bool halfSize, ImageF32& outImg) {
    std::string err;
    if (!decodeRawFd(fd, halfSize, outImg, err)) {
        LOGE("RAW FD decode failed: %s", err.c_str());
        return false;
    }
    return true;
}

bool bitmapToLinear(JNIEnv* env, jobject bitmap, ImageF32& outImg) {
    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS) return false;
    if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return false;
    void* pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) return false;

    outImg.width = static_cast<int>(info.width);
    outImg.height = static_cast<int>(info.height);
    outImg.rgb.resize(static_cast<size_t>(info.width) * info.height * 3);

    const uint8_t* src = reinterpret_cast<const uint8_t*>(pixels);
    parallelForRows(static_cast<int>(info.height), [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint8_t* row = src + static_cast<size_t>(y) * info.stride;
            for (uint32_t x = 0; x < info.width; ++x) {
                size_t di = (static_cast<size_t>(y) * info.width + x) * 3;
                auto toLin = [](uint8_t c) {
                    float s = c / 255.0f;
                    return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
                };
                outImg.rgb[di]     = toLin(row[x * 4]);
                outImg.rgb[di + 1] = toLin(row[x * 4 + 1]);
                outImg.rgb[di + 2] = toLin(row[x * 4 + 2]);
            }
        }
    });
    AndroidBitmap_unlockPixels(env, bitmap);
    return true;
}

} // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_getHardwareSummaryNative(JNIEnv* env, jobject) {
    auto& vk = VulkanComputeAccelerator::instance();
    int threads = ParallelPool::instance().threadCount();
    std::string summary = vk.isAvailable()
        ? (std::string("Vulkan GPU (") + vk.deviceName() + ") + " + std::to_string(threads) + "-Core NEON")
        : (std::to_string(threads) + "-Core ARM64 NEON CPU");
    return env->NewStringUTF(summary.c_str());
}

JNIEXPORT jintArray JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_decodeRawPreviewFdNative(
    JNIEnv* env, jobject, jint fd, jint maxDim, jintArray outDims
) {
    std::vector<uint32_t> argb;
    int w = 0, h = 0;
    std::string err;
    if (!decodeRawPreviewFd(fd, maxDim, argb, w, h, err)) {
        LOGE("Preview FD decode failed: %s", err.c_str());
        return nullptr;
    }
    jint dims[2] = {w, h};
    env->SetIntArrayRegion(outDims, 0, 2, dims);

    jintArray res = env->NewIntArray(static_cast<jsize>(argb.size()));
    env->SetIntArrayRegion(res, 0, static_cast<jsize>(argb.size()), reinterpret_cast<const jint*>(argb.data()));
    return res;
}

JNIEXPORT jintArray JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_probeRawDimensionsFdNative(
    JNIEnv* env, jobject, jint fd, jboolean halfSize
) {
    ImageF32 img;
    if (!decodeRawOrFail(fd, halfSize == JNI_TRUE, img)) return nullptr;
    jint dims[2] = {img.width, img.height};
    jintArray out = env->NewIntArray(2);
    env->SetIntArrayRegion(out, 0, 2, dims);
    return out;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_initSessionNative(
    JNIEnv* env, jobject,
    jstring workDir, jint width, jint height,
    jint stackMode, jboolean useSigmaClip, jboolean resumeExisting
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    gSession = std::make_unique<EngineSession>();
    gSession->workDir = jstrToStd(env, workDir);
    return gSession->accum.initOrResume(
        gSession->workDir, width, height,
        static_cast<StackMode>(stackMode),
        useSigmaClip == JNI_TRUE,
        resumeExisting == JNI_TRUE
    ) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_setSkyMaskNative(
    JNIEnv* env, jobject, jfloatArray mask01, jint maskW, jint maskH, jfloat featherPx
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return JNI_FALSE;
    jsize len = env->GetArrayLength(mask01);
    std::vector<float> m(static_cast<size_t>(len));
    env->GetFloatArrayRegion(mask01, 0, len, m.data());
    return gSession->accum.setSkyMask(m, maskW, maskH, featherPx) ? JNI_TRUE : JNI_FALSE;
}

// Single-pass zero-copy frame processor:
// Decodes RAW via FD (or Bitmap), scores quality, aligns stars, and IMMEDIATELY accumulates in RAM
// if accepted — eliminating the 2x double-decode bottleneck!
JNIEXPORT jfloatArray JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_processFrameSinglePassNative(
    JNIEnv* env, jobject,
    jint rawFdOrNeg1,
    jobject bitmapOrNull,
    jboolean halfSize,
    jboolean isReference,
    jboolean autoDiscard,
    jint overrideMode,       // -1 = auto, 0 = force discard, 1 = force keep
    jboolean isPass2,
    jint alignModel,
    jfloat sigmaKappa,
    jfloatArray thresholds5,
    jdoubleArray inOutHomography9
) {
    // Decode OUTSIDE the session lock so future pipelined decode can overlap cleanly
    ImageF32 img;
    bool decoded = false;
    if (rawFdOrNeg1 >= 0) {
        decoded = decodeRawOrFail(rawFdOrNeg1, halfSize == JNI_TRUE, img);
    } else if (bitmapOrNull != nullptr) {
        decoded = bitmapToLinear(env, bitmapOrNull, img);
    }

    jfloat metrics[8] = {0, 0, 0, 0, 0, static_cast<float>(RejectReason::DECODE_ERROR), 0, 0};
    if (!decoded) {
        jfloatArray out = env->NewFloatArray(8);
        env->SetFloatArrayRegion(out, 0, 8, metrics);
        return out;
    }

    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return nullptr;

    if (gSession->accum.width() == 0) {
        gSession->accum.initOrResume(gSession->workDir, img.width, img.height, StackMode::FREEZE_GROUND, true, false);
    }

    Homography H = Homography::identity();
    if (isPass2 == JNI_TRUE && inOutHomography9 != nullptr) {
        env->GetDoubleArrayRegion(inOutHomography9, 0, 9, H.m);
        H.valid = true;
        bool ok = gSession->accum.accumulateFramePass2(img, H, sigmaKappa);
        metrics[5] = ok ? static_cast<float>(RejectReason::OK) : static_cast<float>(RejectReason::DECODE_ERROR);
        metrics[7] = ok ? 1.0f : 0.0f;
        jfloatArray out = env->NewFloatArray(8);
        env->SetFloatArrayRegion(out, 0, 8, metrics);
        return out;
    }

    QualityThresholds qt;
    if (thresholds5 != nullptr && env->GetArrayLength(thresholds5) >= 5) {
        jfloat t[5];
        env->GetFloatArrayRegion(thresholds5, 0, 5, t);
        qt.minStars = static_cast<int>(t[0]);
        qt.maxFwhm = t[1];
        qt.maxEccentricity = t[2];
        qt.maxSkyBackground = t[3];
        qt.starDetectSigma = t[4];
    }

    std::vector<Star> stars;
    FrameQuality q;
    const auto& mask = gSession->accum.skyMask();
    detectStarsAndQuality(img, mask.empty() ? nullptr : &mask, qt, stars, q);

    if (isReference == JNI_TRUE) {
        gSession->refStars = stars;
        H = Homography::identity();
        H.inliers = static_cast<int>(stars.size());
        q.rejectReason = RejectReason::OK;
    } else if (!gSession->refStars.empty()) {
        H = alignStars(gSession->refStars, stars, static_cast<AlignmentModel>(alignModel));
        if (!H.valid) {
            q.rejectReason = RejectReason::ALIGN_FAILED;
        }
    }

    if (inOutHomography9 != nullptr) {
        env->SetDoubleArrayRegion(inOutHomography9, 0, 9, H.m);
    }

    bool accepted = false;
    if (overrideMode == 1) {
        accepted = H.valid;
    } else if (overrideMode == 0) {
        accepted = false;
    } else if (autoDiscard == JNI_TRUE) {
        accepted = H.valid && (q.rejectReason == RejectReason::OK);
    } else {
        accepted = H.valid;
    }

    if (accepted) {
        gSession->accum.accumulateFramePass1(img, H);
    }

    metrics[0] = static_cast<float>(q.starCount);
    metrics[1] = q.medianFwhm;
    metrics[2] = q.medianEccentricity;
    metrics[3] = q.skyBackground;
    metrics[4] = q.qualityScore;
    metrics[5] = static_cast<float>(q.rejectReason);
    metrics[6] = static_cast<float>(H.inliers);
    metrics[7] = accepted ? 1.0f : 0.0f;

    jfloatArray out = env->NewFloatArray(8);
    env->SetFloatArrayRegion(out, 0, 8, metrics);
    return out;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_flushCheckpointNative(
    JNIEnv*, jobject, jboolean inPass2
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return JNI_FALSE;
    return gSession->accum.flushCheckpoint(inPass2 == JNI_TRUE) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_accumulateDarkFrameFdNative(
    JNIEnv* env, jobject, jint rawFdOrNeg1, jobject bitmapOrNull, jboolean halfSize
) {
    ImageF32 img;
    bool ok = (rawFdOrNeg1 >= 0)
        ? decodeRawOrFail(rawFdOrNeg1, halfSize == JNI_TRUE, img)
        : (bitmapOrNull != nullptr && bitmapToLinear(env, bitmapOrNull, img));
    if (!ok) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return JNI_FALSE;
    return gSession->accum.accumulateDarkFrame(img) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_finalizeMasterDarkNative(
    JNIEnv*, jobject, jint darkCount
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return JNI_FALSE;
    return gSession->accum.finalizeMasterDark(darkCount) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_beginSigmaPass2Native(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return JNI_FALSE;
    return gSession->accum.beginSigmaPass2() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_finalizeStackNative(
    JNIEnv*, jobject, jboolean usedSigmaPass2
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) return JNI_FALSE;
    ImageF32 linear;
    if (!gSession->accum.finalizeToLinearImage(usedSigmaPass2 == JNI_TRUE, linear)) {
        return JNI_FALSE;
    }
    downscaleLinearImage(linear, 1280, gSession->previewLinear);
    return JNI_TRUE;
}

JNIEXPORT jfloatArray JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_loadEditorProjectNative(
    JNIEnv* env, jobject, jstring workDir, jint previewMaxDim
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession) gSession = std::make_unique<EngineSession>();
    gSession->workDir = jstrToStd(env, workDir);

    ImageF32 fullLin;
    if (!loadLinearImage(gSession->workDir + "/stacked_linear.bin", fullLin)) {
        return nullptr;
    }
    downscaleLinearImage(fullLin, previewMaxDim, gSession->previewLinear);

    EditParams autoP = computeAutoEditParams(gSession->previewLinear, nullptr);
    jfloat packed[22];
    packEditParams(autoP, packed);
    jfloatArray out = env->NewFloatArray(22);
    env->SetFloatArrayRegion(out, 0, 22, packed);
    return out;
}

JNIEXPORT jintArray JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_renderEditorPreviewNative(
    JNIEnv* env, jobject, jfloatArray editParams22, jintArray outDims, jintArray outHist1024
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    if (!gSession || gSession->previewLinear.empty()) return nullptr;

    jsize len = env->GetArrayLength(editParams22);
    std::vector<float> arr(static_cast<size_t>(len));
    env->GetFloatArrayRegion(editParams22, 0, len, arr.data());
    EditParams params = unpackEditParams(arr.data(), len);

    ImageF32 display;
    applyAstroEditPipeline(gSession->previewLinear, nullptr, params, display);

    std::vector<uint32_t> argb;
    displayRgbToArgb8888(display, argb);

    if (outHist1024 != nullptr && env->GetArrayLength(outHist1024) >= 1024) {
        std::vector<int32_t> hist;
        computeHistogram(display, hist);
        env->SetIntArrayRegion(outHist1024, 0, 1024, hist.data());
    }

    jint dims[2] = {display.width, display.height};
    env->SetIntArrayRegion(outDims, 0, 2, dims);

    jintArray out = env->NewIntArray(static_cast<jsize>(argb.size()));
    env->SetIntArrayRegion(out, 0, static_cast<jsize>(argb.size()), reinterpret_cast<const jint*>(argb.data()));
    return out;
}

JNIEXPORT jboolean JNICALL
Java_com_darksky_stacker_nativeengine_NativeStackerEngine_exportFullResTiffNative(
    JNIEnv* env, jobject, jstring workDir, jfloatArray editParams22, jstring outTiffPath
) {
    std::lock_guard<std::mutex> lock(gSessionMutex);
    std::string dir = jstrToStd(env, workDir);
    std::string outPath = jstrToStd(env, outTiffPath);

    ImageF32 fullLin;
    if (!loadLinearImage(dir + "/stacked_linear.bin", fullLin)) return JNI_FALSE;

    jsize len = env->GetArrayLength(editParams22);
    std::vector<float> arr(static_cast<size_t>(len));
    env->GetFloatArrayRegion(editParams22, 0, len, arr.data());
    EditParams params = unpackEditParams(arr.data(), len);

    ImageF32 display;
    applyAstroEditPipeline(fullLin, nullptr, params, display);
    return writeTiff16(outPath, display) ? JNI_TRUE : JNI_FALSE;
}

} // extern "C"
