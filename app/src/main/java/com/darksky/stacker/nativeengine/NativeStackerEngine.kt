package com.darksky.stacker.nativeengine

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import com.darksky.stacker.model.AlignmentModel
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.QualityThresholds
import com.darksky.stacker.model.RejectReason
import com.darksky.stacker.model.StackMode

data class FrameAnalysisResult(
    val starCount: Int,
    val medianFwhm: Float,
    val medianEccentricity: Float,
    val skyBackground: Float,
    val qualityScore: Float,
    val rejectReason: RejectReason,
    val inliers: Int,
    val acceptedAndStacked: Boolean,
    val homography: DoubleArray
)

data class RenderedPreview(
    val bitmap: Bitmap,
    val histogram1024: IntArray
)

object NativeStackerEngine {
    init {
        System.loadLibrary("darksky_engine")
    }

    private external fun getHardwareSummaryNative(): String
    private external fun decodeRawPreviewFdNative(fd: Int, maxDim: Int, outDims: IntArray): IntArray?
    private external fun probeRawDimensionsFdNative(fd: Int, halfSize: Boolean): IntArray?

    private external fun initSessionNative(
        workDir: String,
        width: Int,
        height: Int,
        stackMode: Int,
        useSigmaClip: Boolean,
        resumeExisting: Boolean
    ): Boolean

    private external fun setSkyMaskNative(mask01: FloatArray, maskW: Int, maskH: Int, featherPx: Float): Boolean

    private external fun processFrameSinglePassNative(
        rawFdOrNeg1: Int,
        bitmapOrNull: Bitmap?,
        halfSize: Boolean,
        isReference: Boolean,
        autoDiscard: Boolean,
        overrideMode: Int,
        isPass2: Boolean,
        alignModel: Int,
        sigmaKappa: Float,
        thresholds5: FloatArray,
        inOutHomography9: DoubleArray
    ): FloatArray?

    private external fun flushCheckpointNative(inPass2: Boolean): Boolean
    private external fun accumulateDarkFrameFdNative(rawFdOrNeg1: Int, bitmapOrNull: Bitmap?, halfSize: Boolean): Boolean
    private external fun finalizeMasterDarkNative(darkCount: Int): Boolean
    private external fun beginSigmaPass2Native(): Boolean
    private external fun finalizeStackNative(usedSigmaPass2: Boolean): Boolean

    private external fun loadEditorProjectNative(workDir: String, previewMaxDim: Int): FloatArray?
    private external fun renderEditorPreviewNative(editParams22: FloatArray, outDims: IntArray, outHist1024: IntArray): IntArray?
    private external fun exportFullResTiffNative(workDir: String, editParams22: FloatArray, outTiffPath: String): Boolean

    fun getHardwareSummary(): String = runCatching { getHardwareSummaryNative() }.getOrDefault("ARM64 NEON")

    fun isLikelyRaw(fileName: String): Boolean {
        val ext = fileName.substringAfterLast('.', "").lowercase()
        return ext in setOf(
            "arw", "srf", "sr2", // Sony
            "nef", "nrw",        // Nikon (including Nikon Zf)
            "cr3", "cr2", "crw", // Canon (including EOS R CR3)
            "dng",               // Adobe / Leica / Android RAW
            "orf", "ori",        // Olympus / OM System
            "raf",               // Fujifilm
            "rw2",               // Panasonic
            "pef",               // Pentax
            "srw",               // Samsung
            "rwl", "3fr", "iiq", "raw"
        )
    }

    fun decodePreviewBitmap(context: Context, uri: Uri, displayName: String, maxDim: Int = 960): Bitmap? {
        if (isLikelyRaw(displayName)) {
            return try {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                    val dims = IntArray(2)
                    val argb = decodeRawPreviewFdNative(pfd.fd, maxDim, dims) ?: return null
                    if (dims[0] <= 0 || dims[1] <= 0) return null
                    Bitmap.createBitmap(argb, dims[0], dims[1], Bitmap.Config.ARGB_8888)
                }
            } catch (_: Exception) {
                null
            }
        }
        return try {
            val opts = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
            val longest = maxOf(opts.outWidth, opts.outHeight)
            val sample = if (longest > maxDim && maxDim > 0) (longest / maxDim).coerceAtLeast(1) else 1
            val decodeOpts = BitmapFactory.Options().apply {
                inSampleSize = sample
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, decodeOpts) }
        } catch (_: Exception) {
            null
        }
    }

    fun probeFrameDimensions(context: Context, uri: Uri, displayName: String, halfSize: Boolean): Pair<Int, Int>? {
        if (isLikelyRaw(displayName)) {
            return try {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                    val dims = probeRawDimensionsFdNative(pfd.fd, halfSize) ?: return null
                    dims[0] to dims[1]
                }
            } catch (_: Exception) {
                null
            }
        }
        val opts = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
        if (opts.outWidth <= 0 || opts.outHeight <= 0) return null
        val div = if (halfSize) 2 else 1
        return (opts.outWidth / div).coerceAtLeast(1) to (opts.outHeight / div).coerceAtLeast(1)
    }

    fun initSession(
        workDir: String,
        width: Int,
        height: Int,
        mode: StackMode,
        useSigmaClip: Boolean,
        resumeExisting: Boolean
    ): Boolean = initSessionNative(workDir, width, height, mode.nativeValue, useSigmaClip, resumeExisting)

    fun setSkyMask(mask01: FloatArray, maskW: Int, maskH: Int, featherPx: Float): Boolean =
        setSkyMaskNative(mask01, maskW, maskH, featherPx)

    fun processFrameSinglePass(
        context: Context,
        uri: Uri,
        displayName: String,
        halfSize: Boolean,
        isReference: Boolean,
        autoDiscard: Boolean,
        userOverrideKeep: Boolean?,
        isPass2: Boolean,
        alignmentModel: AlignmentModel,
        sigmaKappa: Float,
        thresholds: QualityThresholds,
        homography: DoubleArray = doubleArrayOf(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    ): FrameAnalysisResult {
        val overrideInt = when (userOverrideKeep) {
            true -> 1
            false -> 0
            null -> -1
        }
        val hCopy = homography.copyOf(9)

        val res: FloatArray? = if (isLikelyRaw(displayName)) {
            try {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                    processFrameSinglePassNative(
                        pfd.fd,
                        null,
                        halfSize,
                        isReference,
                        autoDiscard,
                        overrideInt,
                        isPass2,
                        alignmentModel.nativeValue,
                        sigmaKappa,
                        thresholds.toNativeArray(),
                        hCopy
                    )
                }
            } catch (_: Exception) {
                null
            }
        } else {
            val opts = BitmapFactory.Options().apply {
                inSampleSize = if (halfSize) 2 else 1
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            val bmp = try {
                context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
            } catch (_: Exception) {
                null
            }
            try {
                processFrameSinglePassNative(
                    -1,
                    bmp,
                    halfSize,
                    isReference,
                    autoDiscard,
                    overrideInt,
                    isPass2,
                    alignmentModel.nativeValue,
                    sigmaKappa,
                    thresholds.toNativeArray(),
                    hCopy
                )
            } finally {
                bmp?.recycle()
            }
        }

        if (res == null || res.size < 8) {
            return FrameAnalysisResult(0, 0f, 0f, 0f, 0f, RejectReason.DECODE_ERROR, 0, false, hCopy)
        }
        return FrameAnalysisResult(
            starCount = res[0].toInt(),
            medianFwhm = res[1],
            medianEccentricity = res[2],
            skyBackground = res[3],
            qualityScore = res[4],
            rejectReason = RejectReason.fromCode(res[5].toInt()),
            inliers = res[6].toInt(),
            acceptedAndStacked = res[7] > 0.5f,
            homography = hCopy
        )
    }

    fun flushCheckpoint(inPass2: Boolean): Boolean = flushCheckpointNative(inPass2)

    fun accumulateDarkFrame(context: Context, uri: Uri, displayName: String, halfSize: Boolean): Boolean {
        return if (isLikelyRaw(displayName)) {
            try {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { pfd ->
                    accumulateDarkFrameFdNative(pfd.fd, null, halfSize)
                } ?: false
            } catch (_: Exception) {
                false
            }
        } else {
            val opts = BitmapFactory.Options().apply {
                inSampleSize = if (halfSize) 2 else 1
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            val bmp = context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
                ?: return false
            try {
                accumulateDarkFrameFdNative(-1, bmp, halfSize)
            } finally {
                bmp.recycle()
            }
        }
    }

    fun finalizeMasterDark(count: Int): Boolean = finalizeMasterDarkNative(count)
    fun beginSigmaPass2(): Boolean = beginSigmaPass2Native()
    fun finalizeStack(usedSigmaPass2: Boolean): Boolean = finalizeStackNative(usedSigmaPass2)

    fun loadEditorProject(workDir: String, previewMaxDim: Int = 1100): AstroEditParams? {
        val autoArr = loadEditorProjectNative(workDir, previewMaxDim) ?: return null
        return AstroEditParams.fromFloatArray(autoArr)
    }

    fun renderEditorPreview(params: AstroEditParams): RenderedPreview? {
        val dims = IntArray(2)
        val hist = IntArray(1024)
        val argb = renderEditorPreviewNative(params.toFloatArray(), dims, hist) ?: return null
        if (dims[0] <= 0 || dims[1] <= 0) return null
        val bmp = Bitmap.createBitmap(argb, dims[0], dims[1], Bitmap.Config.ARGB_8888)
        return RenderedPreview(bmp, hist)
    }

    fun exportFullResTiff(workDir: String, params: AstroEditParams, outPath: String): Boolean =
        exportFullResTiffNative(workDir, params.toFloatArray(), outPath)
}
