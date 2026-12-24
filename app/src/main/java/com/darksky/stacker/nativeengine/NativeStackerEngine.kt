package com.darksky.stacker.nativeengine

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import com.darksky.stacker.model.AlignmentModel
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.IDENTITY_TRANSFORM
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
    val stacked: Boolean,
    val transform: DoubleArray
)

/** Sky mask as a grid: 1 = sky, 0 = ground. */
class SkyGrid(val values: FloatArray, val width: Int, val height: Int)

data class EditorInfo(val previewWidth: Int, val previewHeight: Int, val fullWidth: Int, val fullHeight: Int)

/** The finished picture: its size, and the affine map from its pixels to those of the stack. */
class PictureFrame(val width: Int, val height: Int, private val m: DoubleArray) {
    fun toStackX(x: Float, y: Float): Float = (m[0] * x + m[1] * y + m[2]).toFloat()
    fun toStackY(x: Float, y: Float): Float = (m[3] * x + m[4] * y + m[5]).toFloat()

    /** Stack to picture, as a, b, c, d, e, f: x' = ax + by + c, y' = dx + ey + f */
    val inverse: FloatArray by lazy {
        val det = m[0] * m[4] - m[1] * m[3]
        val a = m[4] / det
        val b = -m[1] / det
        val d = -m[3] / det
        val e = m[0] / det
        floatArrayOf(a.toFloat(), b.toFloat(), (-(a * m[2] + b * m[5])).toFloat(), d.toFloat(), e.toFloat(), (-(d * m[2] + e * m[5])).toFloat())
    }

    fun sizeFor(longEdge: Int): Pair<Int, Int> {
        val longest = maxOf(width, height)
        if (longEdge <= 0 || longEdge >= longest) return width to height
        fun scaled(v: Int) = Math.round(v.toDouble() * longEdge / longest).toInt().coerceAtLeast(1)
        return scaled(width) to scaled(height)
    }
}

/**
 * Kotlin face of the C++ engine. A decoded frame lives in native memory (up to 250 MB) and is passed around
 * as a handle; whoever decodes one must call [freeFrame].
 */
object NativeStackerEngine {
    init {
        System.loadLibrary("darksky_engine")
    }

    const val NO_FRAME = 0L

    private external fun threadCountNative(): Int

    private external fun decodeFrameNative(fd: Int, bitmap: Bitmap?, halfSize: Boolean, isDark: Boolean, thresholds: FloatArray): Long
    private external fun freeFrameNative(handle: Long)
    private external fun frameSizeNative(handle: Long): IntArray
    private external fun frameQualityNative(handle: Long): FloatArray
    private external fun framePreviewNative(handle: Long, maxDim: Int, outDims: IntArray): IntArray?
    private external fun rawThumbnailNative(fd: Int): ByteArray?
    private external fun detectSkyMaskNative(handle: Long, gridLongEdge: Int, outDims: IntArray): FloatArray?

    private external fun initSessionNative(workDir: String, reference: Long, stackMode: Int, useSigmaClip: Boolean, resume: Boolean): Boolean
    private external fun setSkyMaskNative(mask01: FloatArray, w: Int, h: Int, featherPx: Float): Boolean
    private external fun setReferenceNative(handle: Long, thresholds: FloatArray, freshStack: Boolean)
    private external fun addCalibrationNative(handle: Long): Boolean
    private external fun finalizeMasterDarkNative(): Boolean
    private external fun finalizeMasterFlatNative(): Boolean
    private external fun stackFrameNative(
        handle: Long, isReference: Boolean, autoDiscard: Boolean, overrideMode: Int, alignModel: Int, outTransform: DoubleArray
    ): FloatArray?
    private external fun beginPass2Native(): Boolean
    private external fun stackFramePass2Native(handle: Long, transform: DoubleArray, kappa: Float): Boolean
    private external fun writeCheckpointNative(state: ByteArray): Boolean
    private external fun readCheckpointStateNative(workDir: String): ByteArray?
    private external fun liveViewNative(maxDim: Int, outDims: IntArray): IntArray?
    private external fun finalizeStackNative(): Boolean
    private external fun closeSessionNative()
    private external fun saveFrameCacheNative(handle: Long, path: String): Boolean
    private external fun loadFrameCacheNative(path: String): Long

    private external fun loadSkyNetNative(weights: ByteArray): Boolean
    private external fun openEditorNative(workDir: String, previewLongEdge: Int): IntArray?
    private external fun closeEditorNative()
    private external fun autoParamsNative(): FloatArray?
    private external fun renderPreviewNative(params: FloatArray, bitmap: Bitmap, outHist: IntArray?): Boolean
    private external fun renderRegionNative(params: FloatArray, x: Int, y: Int, w: Int, h: Int, reduce: Int, bitmap: Bitmap): Boolean
    private external fun starCountNative(): Int
    private external fun balanceNative(params: FloatArray, x: Float, y: Float, radius: Float): FloatArray?
    private external fun geometryNative(params: FloatArray, width: Int, height: Int): DoubleArray?
    private external fun exportTiffNative(params: FloatArray, longEdge: Int, path: String, tmpDir: String): Boolean
    private external fun exportBitmapNative(params: FloatArray, longEdge: Int, bitmap: Bitmap, tmpDir: String): Boolean
    private external fun exportFitsNative(path: String): Boolean
    private external fun exportProgressNative(): Float
    private external fun cancelExportNative()

    val threadCount: Int by lazy { threadCountNative() }

    private val rawExtensions = setOf(
        "arw", "srf", "sr2", // Sony
        "nef", "nrw",        // Nikon
        "cr3", "cr2", "crw", // Canon
        "dng",               // Adobe, Leica, phones
        "orf", "ori",        // Olympus / OM System
        "raf",               // Fujifilm
        "rw2",               // Panasonic
        "pef",               // Pentax
        "srw",               // Samsung
        "rwl", "3fr", "iiq", "raw"
    )
    val photoExtensions: Set<String> = rawExtensions + setOf("hif", "heif", "heic", "jpg", "jpeg", "png")

    fun isLikelyRaw(fileName: String): Boolean = fileName.substringAfterLast('.', "").lowercase() in rawExtensions

    /**
     * Whether the AI options can be used. The network ships inside the app as a small file and runs in the engine:
     * nothing is downloaded and no picture leaves the phone.
     */
    @Volatile
    private var netReady: Boolean? = null

    fun loadSkyNet(context: Context): Boolean = netReady ?: try {
        context.assets.open(SKY_NET).use { loadSkyNetNative(it.readBytes()) }
    } catch (_: java.io.IOException) {
        false
    }.also { netReady = it }

    private const val SKY_NET = "sky_net.bin"

    // --- Frames ---

    /** Decodes and measures a frame. Thread-safe. Returns [NO_FRAME] when the file cannot be read. */
    fun decodeFrame(
        context: Context,
        uri: Uri,
        displayName: String,
        halfSize: Boolean,
        isDark: Boolean = false,
        thresholds: QualityThresholds = QualityThresholds()
    ): Long {
        val limits = thresholds.toNativeArray()
        if (isLikelyRaw(displayName)) {
            return try {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { decodeFrameNative(it.fd, null, halfSize, isDark, limits) } ?: NO_FRAME
            } catch (_: java.io.IOException) {
                NO_FRAME
            } catch (_: SecurityException) {
                NO_FRAME
            }
        }
        val bitmap = decodeBitmap(context, uri, if (halfSize) 2 else 1) ?: return NO_FRAME
        return try {
            decodeFrameNative(-1, bitmap, halfSize, isDark, limits)
        } finally {
            bitmap.recycle()
        }
    }

    fun freeFrame(handle: Long) {
        if (handle != NO_FRAME) freeFrameNative(handle)
    }

    fun frameSize(handle: Long): Pair<Int, Int> = frameSizeNative(handle).let { it[0] to it[1] }

    /** Quality score 0..100 and the verdict against the thresholds the frame was decoded with. */
    fun frameQuality(handle: Long): Pair<Float, RejectReason> =
        frameQualityNative(handle).let { it[0] to RejectReason.fromCode(it[5].toInt()) }

    fun framePreview(handle: Long, maxDim: Int): Bitmap? {
        val dims = IntArray(2)
        val argb = framePreviewNative(handle, maxDim, dims) ?: return null
        return Bitmap.createBitmap(argb, dims[0], dims[1], Bitmap.Config.ARGB_8888)
    }

    fun detectSkyMask(handle: Long, gridLongEdge: Int = 512): SkyGrid? {
        val dims = IntArray(2)
        val values = detectSkyMaskNative(handle, gridLongEdge, dims) ?: return null
        return SkyGrid(values, dims[0], dims[1])
    }

    /** The camera's embedded JPEG for RAW files, or a reduced decode for ordinary images. Fast. */
    fun thumbnail(context: Context, uri: Uri, displayName: String, maxDim: Int): Bitmap? = try {
        if (isLikelyRaw(displayName)) {
            val jpeg = context.contentResolver.openFileDescriptor(uri, "r")?.use { rawThumbnailNative(it.fd) }
            jpeg?.let { bytes ->
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
                val opts = BitmapFactory.Options().apply { inSampleSize = sampleFor(bounds.outWidth, bounds.outHeight, maxDim) }
                BitmapFactory.decodeByteArray(bytes, 0, bytes.size, opts)
            }
        } else {
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, bounds) }
            decodeBitmap(context, uri, sampleFor(bounds.outWidth, bounds.outHeight, maxDim))
        }
    } catch (_: java.io.IOException) {
        null
    } catch (_: SecurityException) {
        null
    }

    private fun sampleFor(w: Int, h: Int, maxDim: Int): Int {
        var sample = 1
        while (maxOf(w, h) / (sample * 2) >= maxDim) sample *= 2
        return sample
    }

    private fun decodeBitmap(context: Context, uri: Uri, sample: Int): Bitmap? = try {
        val opts = BitmapFactory.Options().apply {
            inSampleSize = sample
            inPreferredConfig = Bitmap.Config.ARGB_8888
        }
        context.contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
    } catch (_: java.io.IOException) {
        null
    } catch (_: SecurityException) {
        null
    }

    // --- Stacking session ---

    fun initSession(workDir: String, reference: Long, mode: StackMode, useSigmaClip: Boolean, resume: Boolean): Boolean =
        initSessionNative(workDir, reference, mode.nativeValue, useSigmaClip, resume)

    fun setSkyMask(grid: SkyGrid, featherPx: Float): Boolean = setSkyMaskNative(grid.values, grid.width, grid.height, featherPx)

    fun setReference(handle: Long, thresholds: QualityThresholds, freshStack: Boolean) =
        setReferenceNative(handle, thresholds.toNativeArray(), freshStack)

    /** Adds a dark or a flat. Finish one kind before starting the other. */
    fun addCalibration(handle: Long): Boolean = addCalibrationNative(handle)
    fun finalizeMasterDark(): Boolean = finalizeMasterDarkNative()

    /** False when the flats are too dark or burnt out to say anything about the lens. */
    fun finalizeMasterFlat(): Boolean = finalizeMasterFlatNative()

    fun stackFrame(handle: Long, isReference: Boolean, autoDiscard: Boolean, userOverrideKeep: Boolean?, alignment: AlignmentModel): FrameAnalysisResult {
        val transform = IDENTITY_TRANSFORM
        val override = when (userOverrideKeep) {
            true -> 1
            false -> 0
            null -> -1
        }
        val r = if (handle == NO_FRAME) null else stackFrameNative(handle, isReference, autoDiscard, override, alignment.nativeValue, transform)
        r ?: return FrameAnalysisResult(0, 0f, 0f, 0f, 0f, RejectReason.DECODE_ERROR, 0, false, transform)
        return FrameAnalysisResult(
            starCount = r[0].toInt(),
            medianFwhm = r[1],
            medianEccentricity = r[2],
            skyBackground = r[3],
            qualityScore = r[4],
            rejectReason = RejectReason.fromCode(r[5].toInt()),
            inliers = r[6].toInt(),
            stacked = r[7] > 0.5f,
            transform = transform
        )
    }

    fun beginPass2(): Boolean = beginPass2Native()
    fun stackFramePass2(handle: Long, transform: DoubleArray, kappa: Float): Boolean =
        handle != NO_FRAME && stackFramePass2Native(handle, transform, kappa)

    /** Saves the pixels and [state] together, atomically. */
    fun writeCheckpoint(state: String): Boolean = writeCheckpointNative(state.toByteArray(Charsets.UTF_8))
    fun readCheckpointState(workDir: String): String? = readCheckpointStateNative(workDir)?.toString(Charsets.UTF_8)

    fun liveView(maxDim: Int): Bitmap? {
        val dims = IntArray(2)
        val argb = liveViewNative(maxDim, dims) ?: return null
        return Bitmap.createBitmap(argb, dims[0], dims[1], Bitmap.Config.ARGB_8888)
    }

    fun finalizeStack(): Boolean = finalizeStackNative()

    /** Frees the accumulators (gigabytes at full size). */
    fun closeSession() = closeSessionNative()

    fun saveFrameCache(handle: Long, path: String): Boolean = saveFrameCacheNative(handle, path)
    fun loadFrameCache(path: String): Long = loadFrameCacheNative(path)

    // --- Editor ---

    fun openEditor(workDir: String, previewLongEdge: Int = 1600): EditorInfo? =
        openEditorNative(workDir, previewLongEdge)?.let { EditorInfo(it[0], it[1], it[2], it[3]) }

    fun closeEditor() = closeEditorNative()

    fun autoParams(): AstroEditParams? = autoParamsNative()?.let { AstroEditParams.fromFloatArray(it) }

    /** Draws the edited preview into [bitmap], which must be previewWidth x previewHeight. */
    fun renderPreview(params: AstroEditParams, bitmap: Bitmap, histogram: IntArray?): Boolean =
        renderPreviewNative(params.toFloatArray(), bitmap, histogram)

    /** Draws a full-resolution region; every [reduce] x [reduce] pixels become one in [bitmap]. */
    fun renderRegion(params: AstroEditParams, x: Int, y: Int, w: Int, h: Int, reduce: Int, bitmap: Bitmap): Boolean =
        renderRegionNative(params.toFloatArray(), x, y, w, h, reduce, bitmap)

    /** Stars the editor knows one by one. */
    fun starCount(): Int = starCountNative()

    /** Red and blue gains that make the average star white, or null when there are too few stars. */
    fun balanceFromStars(params: AstroEditParams): Pair<Float, Float>? = balanceNative(params.toFloatArray(), 0f, 0f, 0f)?.let { it[0] to it[1] }

    /** Red and blue gains that make the sky around a point of the stack grey. */
    fun balanceFromPoint(params: AstroEditParams, x: Float, y: Float, radius: Float): Pair<Float, Float>? =
        balanceNative(params.toFloatArray(), x, y, radius)?.let { it[0] to it[1] }

    /** Where the cropped and turned picture sits on the stack. Needs no open editor. */
    fun frame(params: AstroEditParams, width: Int, height: Int): PictureFrame =
        geometryNative(params.toFloatArray(), width, height)!!.let { PictureFrame(it[0].toInt(), it[1].toInt(), it.copyOfRange(2, 8)) }

    /** [longEdge] 0 keeps every pixel. [tmpDir] needs room for the picture when it is turned or scaled. */
    fun exportTiff(params: AstroEditParams, longEdge: Int, path: String, tmpDir: String): Boolean = exportTiffNative(params.toFloatArray(), longEdge, path, tmpDir)

    /** Draws the finished picture into [bitmap], which must have the size [PictureFrame.sizeFor] gives. */
    fun exportBitmap(params: AstroEditParams, longEdge: Int, bitmap: Bitmap, tmpDir: String): Boolean =
        exportBitmapNative(params.toFloatArray(), longEdge, bitmap, tmpDir)

    /** The unedited linear stack, for Siril, PixInsight and other desktop programs. */
    fun exportFits(path: String): Boolean = exportFitsNative(path)

    val exportProgress: Float get() = exportProgressNative()
    fun cancelExport() = cancelExportNative()
}
