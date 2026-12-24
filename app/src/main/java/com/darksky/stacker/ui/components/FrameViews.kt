package com.darksky.stacker.ui.components

import android.graphics.Bitmap
import android.net.Uri
import android.util.LruCache
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.material3.MaterialTheme
import com.darksky.stacker.model.FrameItem
import com.darksky.stacker.nativeengine.NativeStackerEngine
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext

private object Thumbnails {
    private val cache = object : LruCache<String, Bitmap>(24 * 1024) {
        override fun sizeOf(key: String, value: Bitmap): Int = value.byteCount / 1024
    }
    private val slots = Semaphore(3) // a fast scroll must not open a hundred RAW files at once

    fun cached(uri: String): Bitmap? = cache.get(uri)

    suspend fun load(context: android.content.Context, frame: FrameItem): Bitmap? = cached(frame.uriString) ?: slots.withPermit {
        withContext(Dispatchers.IO) {
            NativeStackerEngine.thumbnail(context, Uri.parse(frame.uriString), frame.displayName, 240)?.also { cache.put(frame.uriString, it) }
        }
    }
}

@Composable
fun FrameThumbnail(frame: FrameItem, modifier: Modifier = Modifier) {
    val context = LocalContext.current.applicationContext
    val bitmap by produceState(Thumbnails.cached(frame.uriString), frame.uriString) { value = Thumbnails.load(context, frame) }
    Box(modifier.clip(MaterialTheme.shapes.small).background(MaterialTheme.colorScheme.surfaceContainerHighest)) {
        bitmap?.let {
            Image(it.asImageBitmap(), contentDescription = null, contentScale = ContentScale.Crop, modifier = Modifier.matchParentSize())
        }
    }
}

/** Star size frame by frame: short bars are sharp. Focus drift, dew and cloud show up as a shape at a glance. */
@Composable
fun SharpnessChart(frames: List<FrameItem>, total: Int, modifier: Modifier = Modifier) {
    val kept = MaterialTheme.colorScheme.secondary
    val dropped = MaterialTheme.colorScheme.error
    val track = MaterialTheme.colorScheme.outlineVariant
    Canvas(modifier) {
        val n = total.coerceAtLeast(1)
        val step = size.width / n
        val bar = (step * 0.7f).coerceAtLeast(1f)
        val sizes = frames.filter { it.medianFwhm > 0f }.map { it.medianFwhm }.sorted()
        // Scale to the typical frame, so one blurred outlier does not flatten all the others
        val top = if (sizes.isEmpty()) 1f else maxOf(sizes[sizes.size / 2] * 2.2f, sizes[(sizes.size * 9) / 10] * 1.1f)
        drawLine(track, Offset(0f, size.height), Offset(size.width, size.height), strokeWidth = 1f)
        frames.forEachIndexed { i, f ->
            val h = (f.medianFwhm / top).coerceIn(0.06f, 1f) * size.height
            drawRoundRect(
                color = if (f.stacked) kept else dropped,
                topLeft = Offset(i * step + (step - bar) / 2, size.height - h),
                size = Size(bar, h),
                cornerRadius = CornerRadius(bar / 3)
            )
        }
    }
}
