package com.darksky.stacker.data

import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.nativeengine.EditorInfo
import com.darksky.stacker.nativeengine.NativeStackerEngine
import java.io.File
import java.io.IOException
import java.io.OutputStream

/** Writes full-resolution results into Pictures/DarkSkyStacker. Call off the main thread. */
class Exporter(private val context: Context) {

    fun jpeg(name: String, info: EditorInfo, params: AstroEditParams): Uri {
        val bitmap = Bitmap.createBitmap(info.fullWidth, info.fullHeight, Bitmap.Config.ARGB_8888)
        try {
            if (!NativeStackerEngine.exportBitmap(params, bitmap)) throw IOException("render failed")
            return save("${safe(name)}.jpg", "image/jpeg") { out ->
                if (!bitmap.compress(Bitmap.CompressFormat.JPEG, 95, out)) throw IOException("encoding failed")
            }
        } finally {
            bitmap.recycle()
        }
    }

    fun tiff16(name: String, params: AstroEditParams): Uri {
        val tmp = File(context.cacheDir, "export.tiff")
        try {
            if (!NativeStackerEngine.exportTiff(params, tmp.path)) throw IOException("not enough storage")
            return save("${safe(name)}_16bit.tiff", "image/tiff") { out -> tmp.inputStream().use { it.copyTo(out, 1 shl 20) } }
        } finally {
            tmp.delete()
        }
    }

    private fun save(fileName: String, mime: String, write: (OutputStream) -> Unit): Uri {
        val resolver = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, fileName)
            put(MediaStore.Images.Media.MIME_TYPE, mime)
            put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/DarkSkyStacker")
            put(MediaStore.Images.Media.IS_PENDING, 1) // hidden from the gallery until it is complete
        }
        val uri = resolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values) ?: throw IOException("gallery refused the file")
        try {
            (resolver.openOutputStream(uri) ?: throw IOException("gallery refused the file")).use(write)
            resolver.update(uri, ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }, null, null)
            return uri
        } catch (e: Exception) {
            resolver.delete(uri, null, null)
            throw e
        }
    }

    private fun safe(name: String) = name.replace(Regex("[^\\p{L}\\p{N}_-]+"), "_").trim('_').ifEmpty { "stack" }
}
