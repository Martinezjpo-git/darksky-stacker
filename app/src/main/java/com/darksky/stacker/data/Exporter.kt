package com.darksky.stacker.data

import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import androidx.core.content.FileProvider
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.EditKey
import com.darksky.stacker.nativeengine.EditorInfo
import com.darksky.stacker.nativeengine.NativeStackerEngine
import java.io.File
import java.io.IOException

enum class ExportFormat(val label: String, val detail: String, val extension: String, val mime: String) {
    JPEG("JPEG", "For sharing and printing", "jpg", "image/jpeg"),
    PNG("PNG", "No compression losses, 8-bit", "png", "image/png"),
    TIFF("TIFF", "16-bit, for Lightroom or Photoshop", "tiff", "image/tiff"),
    FITS("FITS", "The unedited 32-bit stack, for Siril or PixInsight", "fits", "application/fits")
}

enum class ExportLayer(val label: String, val suffix: String, val value: Float) {
    PICTURE("Picture", "", 0f),
    STARLESS("Without stars", "_starless", 1f),
    STARS("Stars only", "_stars", 2f)
}

data class ExportRequest(
    val format: ExportFormat = ExportFormat.JPEG,
    val quality: Int = 95,
    val longEdge: Int = 0, // 0 = every pixel
    val layer: ExportLayer = ExportLayer.PICTURE
)

/**
 * Writes finished pictures. They are rendered into the app's private cache first and leave it only when
 * the person saves or shares them. Call off the main thread.
 */
class Exporter(private val context: Context) {
    private val folder: File get() = File(context.cacheDir, "exports").apply { mkdirs() }

    fun render(name: String, info: EditorInfo, params: AstroEditParams, request: ExportRequest): File {
        // Whoever received an earlier export has had an hour to read it
        folder.listFiles()?.filter { System.currentTimeMillis() - it.lastModified() > 3_600_000L }?.forEach { it.delete() }
        val out = File(folder, safeName(name) + (if (request.format == ExportFormat.FITS) "_linear" else request.layer.suffix) + "." + request.format.extension)
        val edit = params.with(EditKey.layer to request.layer.value)
        try {
            val ok = when (request.format) {
                ExportFormat.FITS -> NativeStackerEngine.exportFits(out.path)
                ExportFormat.TIFF -> NativeStackerEngine.exportTiff(edit, request.longEdge, out.path, context.cacheDir.path)
                ExportFormat.JPEG, ExportFormat.PNG -> bitmapFile(edit, info, request, out)
            }
            if (!ok) throw IOException("render failed")
            return out
        } catch (e: Throwable) {
            out.delete()
            throw e
        }
    }

    private fun bitmapFile(edit: AstroEditParams, info: EditorInfo, request: ExportRequest, out: File): Boolean {
        val (w, h) = NativeStackerEngine.frame(edit, info.fullWidth, info.fullHeight).sizeFor(request.longEdge)
        val bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        try {
            if (!NativeStackerEngine.exportBitmap(edit, request.longEdge, bitmap, context.cacheDir.path)) return false
            val format = if (request.format == ExportFormat.PNG) Bitmap.CompressFormat.PNG else Bitmap.CompressFormat.JPEG
            return out.outputStream().buffered(1 shl 20).use { bitmap.compress(format, request.quality.coerceIn(50, 100), it) }
        } finally {
            bitmap.recycle()
        }
    }

    /** Copies into Pictures/DarkSkyStacker, or Download/DarkSkyStacker for FITS, which is not a picture to Android. */
    fun saveToGallery(file: File, format: ExportFormat): Uri {
        val resolver = context.contentResolver
        val picture = format != ExportFormat.FITS
        val collection = if (picture) MediaStore.Images.Media.EXTERNAL_CONTENT_URI else MediaStore.Downloads.EXTERNAL_CONTENT_URI
        val values = ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, file.name)
            put(MediaStore.MediaColumns.MIME_TYPE, format.mime)
            put(MediaStore.MediaColumns.RELATIVE_PATH, (if (picture) Environment.DIRECTORY_PICTURES else Environment.DIRECTORY_DOWNLOADS) + "/DarkSkyStacker")
            put(MediaStore.MediaColumns.IS_PENDING, 1) // hidden from the gallery until it is complete
        }
        val uri = resolver.insert(collection, values) ?: throw IOException("gallery refused the file")
        try {
            copyTo(file, uri)
            resolver.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
            return uri
        } catch (e: Exception) {
            resolver.delete(uri, null, null)
            throw e
        }
    }

    /** Into a place chosen with the system's file picker, which includes Drive and other cloud apps. */
    fun copyTo(file: File, target: Uri) {
        (context.contentResolver.openOutputStream(target) ?: throw IOException("the place chosen cannot be written to")).use { out ->
            file.inputStream().use { it.copyTo(out, 1 shl 20) }
        }
    }

    /** Offers the file to another app, which may read this one file and nothing else. False if [toPackage] is not installed. */
    fun share(from: Context, file: File, mime: String, toPackage: String? = null): Boolean {
        val uri = FileProvider.getUriForFile(context, context.packageName + ".exports", file)
        val send = Intent(Intent.ACTION_SEND)
            .setType(mime)
            .putExtra(Intent.EXTRA_STREAM, uri)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        send.clipData = ClipData.newRawUri(null, uri)
        return try {
            from.startActivity(if (toPackage != null) send.setPackage(toPackage) else Intent.createChooser(send, null))
            true
        } catch (_: ActivityNotFoundException) {
            false
        }
    }

    companion object {
        const val GOOGLE_PHOTOS = "com.google.android.apps.photos"
        const val GOOGLE_DRIVE = "com.google.android.apps.docs"

        fun safeName(name: String): String = name.replace(Regex("[^\\p{L}\\p{N}_-]+"), "_").trim('_').take(80).ifEmpty { "stack" }
    }
}
