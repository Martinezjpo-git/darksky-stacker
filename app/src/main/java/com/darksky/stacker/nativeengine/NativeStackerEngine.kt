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

    private external fun decodeRawPreviewNative(rawBytes: ByteArray, maxDim: Int, outDims: IntArray): IntArray?
    private external fun probeRawDimensionsNative(rawBytes: ByteArray, halfSize: Boolean): IntArray?
    private external fun initSessionNative(
        workDir: String,
        width: Int,
        height: Int,
        stackMode: Int,
        useSigmaClip: Boolean,
        resumeExisting: Boolean
    ): Boolean

    private external fun setSkyMaskNative(mask01: FloatArray, maskW: Int, maskH: Int, featherPx: Float): Boolean

    private external fun analyzeAndProcessFrameNative(
        rawBytesOrNull: ByteArray?,
        bitmapOrNull: Bitmap?,
        halfSize: Boolean,
        isReference: Boolean,
        accumulatePass1: Boolean,
        accumulatePass2: Boolean,
        alignModel: Int,
        sigmaKappa: Float,
        thresholds5: FloatArray,
        inOutHomography9: DoubleArray
    ): FloatArray?

    private external fun accumulateDarkFrameNative(rawBytesOrNull: ByteArray?, bitmapOrNull: Bitmap?, halfSize: Boolean): Boolean
    private external fun finalizeMasterDarkNative(darkCount: Int): Boolean
    private external fun beginSigmaPass2Native(): Boolean
    private external fun finalizeStackNative(usedSigmaPass2: Boolean): Boolean

    private external fun loadEditorProjectNative(workDir: String, previewMaxDim: Int): FloatArray?
    private external fun renderEditorPreviewNative(editParams22: FloatArray, outDims: IntArray, outHist1024: IntArray): IntArray?
    private external fun exportFullResTiffNative(workDir: String, editParams22: FloatArray, outTiffPath: String): Boolean

    fun isLikelyRaw(fileName: String): Boolean {
        val ext = fileName.substringAfterLast('.', "").lowercase()
        return ext in setOf("arw", "dng", "cr2", "cr3", "nef", "nrw", "orf", "raf", "rw2", "pef", "srw", "raw")
    }

    fun readUriBytes(context: Context, uri: Uri): ByteArray? = try {
        context.contentResolver.openInputStream(uri)?.use { it.readBytes() }
    } catch (_: Exception) {
        null
    }

    fun decodePreviewBitmap(context: Context, uri: Uri, displayName: String, maxDim: Int = 960): Bitmap? {
        if (isLikelyRaw(displayName)) {
            val bytes = readUriBytes(context, uri) ?: return null
            val dims = IntArray(2)
            val argb = decodeRawPreviewNative(bytes, maxDim, dims) ?: return null
            if (dims[0] <= 0 || dims[1] <= 0) return null
            return Bitmap.createBitmap(argb, dims[0], dims[1], Bitmap.Config.ARGB_8888)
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
            val bytes = readUriBytes(context, uri) ?: return null
            val dims = probeRawDimensionsNative(bytes, halfSize) ?: return null
            return dims[0] to dims[1]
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

    fun processFrame(
        context: Context,
        uri: Uri,
        displayName: String,
        halfSize: Boolean,
        isReference: Boolean,
        accumulatePass1: Boolean,
        accumulatePass2: Boolean,
        alignmentModel: AlignmentModel,
        sigmaKappa: Float,
        thresholds: QualityThresholds,
        homography: DoubleArray = doubleArrayOf(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    ): FrameAnalysisResult {
        var rawBytes: ByteArray? = null
        var bmp: Bitmap? = null
        if (isLikelyRaw(displayName)) {
            rawBytes = readUriBytes(context, uri)
        } else {
            val opts = BitmapFactory.Options().apply {
                inSampleSize = if (halfSize) 2 else 1
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            bmp = try {
                context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
            } catch (_: Exception) {
                null
            }
        }

        val hCopy = homography.copyOf(9)
        val res = try {
            analyzeAndProcessFrameNative(
                rawBytes,
                bmp,
                halfSize,
                isReference,
                accumulatePass1,
                accumulatePass2,
                alignmentModel.nativeValue,
                sigmaKappa,
                thresholds.toNativeArray(),
                hCopy
            )
        } finally {
            bmp?.recycle()
        }

        if (res == null || res.size < 7) {
            return FrameAnalysisResult(0, 0f, 0f, 0f, 0f, RejectReason.DECODE_ERROR, 0, hCopy)
        }
        return FrameAnalysisResult(
            starCount = res[0].toInt(),
            medianFwhm = res[1],
            medianEccentricity = res[2],
            skyBackground = res[3],
            qualityScore = res[4],
            rejectReason = RejectReason.fromCode(res[5].toInt()),
            inliers = res[6].toInt(),
            homography = hCopy
        )
    }

    fun accumulateDarkFrame(context: Context, uri: Uri, displayName: String, halfSize: Boolean): Boolean {
        return if (isLikelyRaw(displayName)) {
            val bytes = readUriBytes(context, uri) ?: return false
            accumulateDarkFrameNative(bytes, null, halfSize)
        } else {
            val opts = BitmapFactory.Options().apply {
                inSampleSize = if (halfSize) 2 else 1
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            val bmp = context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
                ?: return false
            try {
                accumulateDarkFrameNative(null, bmp, halfSize)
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
