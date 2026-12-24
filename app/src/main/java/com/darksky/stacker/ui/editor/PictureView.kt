package com.darksky.stacker.ui.editor

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.*
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.EditKey
import com.darksky.stacker.model.HealStroke
import com.darksky.stacker.nativeengine.EditorInfo
import com.darksky.stacker.nativeengine.NativeStackerEngine
import com.darksky.stacker.nativeengine.PictureFrame
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.roundToInt
import kotlin.math.sqrt

/** What a finger on the picture does. */
enum class Touch { LOOK, HEAL, PICK_GREY, CROP }

/** Which part of the finished picture is on screen. Coordinates are pixels of the finished picture. */
@Stable
class Viewport {
    var frame by mutableStateOf<PictureFrame?>(null)
        private set
    var screen by mutableStateOf(IntSize.Zero)
    var zoom by mutableFloatStateOf(1f)
        private set
    private var center by mutableStateOf(Offset.Zero)

    fun show(f: PictureFrame) {
        val old = frame
        frame = f
        if (old == null || old.width != f.width || old.height != f.height) {
            zoom = 1f
            center = Offset(f.width / 2f, f.height / 2f)
        }
    }

    private val fit: Float
        get() = frame?.let { if (screen.width == 0) 1f else minOf(screen.width / it.width.toFloat(), screen.height / it.height.toFloat()) } ?: 1f

    /** Screen pixels per picture pixel */
    val scale: Float get() = fit * zoom

    fun transform(around: Offset, pan: Offset, factor: Float) {
        val anchor = toPicture(around)
        zoom = (zoom * factor).coerceIn(1f, (3f / fit).coerceAtLeast(1f))
        center = clamp(anchor - (around + pan - middle()) / scale)
    }

    /** Fit to screen, or one picture pixel per screen pixel at the tapped point */
    fun toggle(at: Offset) = if (zoom > 1.01f) {
        zoom = 1f
        center = clamp(center)
    } else transform(at, Offset.Zero, 1f / fit)

    private fun middle() = Offset(screen.width / 2f, screen.height / 2f)

    private fun clamp(c: Offset): Offset {
        val f = frame ?: return c
        val hw = screen.width / 2f / scale
        val hh = screen.height / 2f / scale
        return Offset(
            if (hw * 2 >= f.width) f.width / 2f else c.x.coerceIn(hw, f.width - hw),
            if (hh * 2 >= f.height) f.height / 2f else c.y.coerceIn(hh, f.height - hh)
        )
    }

    fun toScreen(p: Offset): Offset = (p - center) * scale + middle()
    fun toPicture(p: Offset): Offset = center + (p - middle()) / scale

    fun toStack(p: Offset): Offset {
        val f = frame ?: return Offset.Zero
        val q = toPicture(p)
        return Offset(f.toStackX(q.x, q.y), f.toStackY(q.x, q.y))
    }

    /** Stack pixels to screen, as a 4 x 4 matrix */
    fun stackToScreen(): Matrix {
        val v = frame?.inverse ?: return Matrix()
        val origin = toScreen(Offset.Zero)
        val s = scale
        return Matrix().apply {
            this[0, 0] = v[0] * s
            this[1, 0] = v[1] * s
            this[3, 0] = v[2] * s + origin.x
            this[0, 1] = v[3] * s
            this[1, 1] = v[4] * s
            this[3, 1] = v[5] * s + origin.y
        }
    }
}

/** A sharp render of the visible part, valid only for the settings it was made with. */
private class Detail(val image: ImageBitmap, val x: Int, val y: Int, val w: Int, val h: Int, val params: AstroEditParams)

/** Crop rectangle in fractions of the uncropped, turned picture. */
data class CropBox(val left: Float, val top: Float, val right: Float, val bottom: Float) {
    companion object {
        fun of(p: AstroEditParams) = CropBox(p[EditKey.cropLeft], p[EditKey.cropTop], p[EditKey.cropRight], p[EditKey.cropBottom])
    }

    fun applyTo(p: AstroEditParams) = p.with(EditKey.cropLeft to left, EditKey.cropTop to top, EditKey.cropRight to right, EditKey.cropBottom to bottom)
}

/** The picture with pinch zoom. Zoomed in, the visible part is re-rendered from the full-resolution stack. */
@Composable
fun PictureView(
    info: EditorInfo,
    view: Viewport,
    params: AstroEditParams,
    image: ImageBitmap?,
    comparing: Boolean,
    histogram: IntArray,
    status: String?,
    touch: Touch,
    healRadius: Float,
    crop: CropBox?,
    aspect: Float?,
    renderThread: CoroutineDispatcher,
    onHeal: (HealStroke) -> Unit,
    onPick: (Offset) -> Unit,
    onCrop: (CropBox, Boolean) -> Unit,
    modifier: Modifier
) {
    var detail by remember(info) { mutableStateOf<Detail?>(null) }
    var stroke by remember { mutableStateOf<Pair<Offset, Offset>?>(null) }
    val heal by rememberUpdatedState(onHeal)
    val pick by rememberUpdatedState(onPick)
    val cropTo by rememberUpdatedState(onCrop)
    val box by rememberUpdatedState(crop)
    val ratio by rememberUpdatedState(aspect)
    val radius by rememberUpdatedState(healRadius)
    val longEdge = maxOf(info.fullWidth, info.fullHeight).toFloat()
    val matrix = view.stackToScreen()

    LaunchedEffect(view, params, view.frame, matrix.values.toList(), view.screen) {
        val s = view.scale
        if (view.screen.width == 0 || s <= info.previewWidth / info.fullWidth.toFloat() * 1.05f) {
            detail = null
            return@LaunchedEffect
        }
        delay(150) // wait for the fingers to settle
        val reduce = (1f / s).toInt().coerceAtLeast(1)
        val w = view.screen.width.toFloat()
        val h = view.screen.height.toFloat()
        val corners = listOf(Offset.Zero, Offset(w, 0f), Offset(0f, h), Offset(w, h)).map { view.toStack(it) }
        val x0 = floor(corners.minOf { it.x }).toInt().coerceIn(0, info.fullWidth - 1) / reduce * reduce
        val y0 = floor(corners.minOf { it.y }).toInt().coerceIn(0, info.fullHeight - 1) / reduce * reduce
        val cols = ((ceil(corners.maxOf { it.x }).toInt() + reduce).coerceAtMost(info.fullWidth) - x0) / reduce
        val rows = ((ceil(corners.maxOf { it.y }).toInt() + reduce).coerceAtMost(info.fullHeight) - y0) / reduce
        if (cols < 1 || rows < 1) return@LaunchedEffect
        val bitmap = Bitmap.createBitmap(cols, rows, Bitmap.Config.ARGB_8888)
        val ok = withContext(renderThread) { NativeStackerEngine.renderRegion(params, x0, y0, cols * reduce, rows * reduce, reduce, bitmap) }
        if (ok) detail = Detail(bitmap.asImageBitmap(), x0, y0, cols * reduce, rows * reduce, params)
    }

    Box(modifier.background(Color.Black).clipToBounds().onSizeChanged { view.screen = it }) {
        Canvas(
            Modifier
                .fillMaxSize()
                .pointerInput(view, touch) {
                    when (touch) {
                        Touch.LOOK -> detectTapGestures(onDoubleTap = { view.toggle(it) })
                        Touch.PICK_GREY -> detectTapGestures(onTap = { pick(view.toStack(it)) })
                        else -> Unit
                    }
                }
                .pointerInput(view, touch) {
                    when (touch) {
                        Touch.HEAL -> awaitEachGesture {
                            // One finger draws, two move the picture
                            val down = awaitFirstDown()
                            var end = down.position
                            var moving = false
                            stroke = down.position to end
                            while (true) {
                                val event = awaitPointerEvent()
                                if (event.changes.count { it.pressed } > 1) {
                                    moving = true
                                    stroke = null
                                    view.transform(event.calculateCentroid(), event.calculatePan(), event.calculateZoom())
                                } else if (!moving) {
                                    end = event.changes.first().position
                                    stroke = down.position to end
                                }
                                event.changes.forEach { it.consume() }
                                if (event.changes.none { it.pressed }) break
                            }
                            stroke = null
                            if (!moving) {
                                val a = view.toStack(down.position) / longEdge
                                val b = view.toStack(end) / longEdge
                                heal(HealStroke(a.x, a.y, b.x, b.y, radius))
                            }
                        }
                        Touch.CROP -> awaitEachGesture {
                            val down = awaitFirstDown()
                            val start = box ?: return@awaitEachGesture
                            val f = view.frame ?: return@awaitEachGesture
                            val grip = CropGrip.at(down.position, start, f, view, 36.dp.toPx())
                            while (true) {
                                val event = awaitPointerEvent()
                                val moved = (event.changes.first().position - down.position) / view.scale
                                val next = grip.drag(start, moved.x / f.width, moved.y / f.height, ratio?.let { it * f.height / f.width })
                                val up = event.changes.none { it.pressed }
                                cropTo(next, up)
                                event.changes.forEach { it.consume() }
                                if (up) break
                            }
                        }
                        else -> detectTransformGestures { centroid, pan, zoom, _ -> view.transform(centroid, pan, zoom) }
                    }
                }
        ) {
            val f = view.frame ?: return@Canvas
            val a = view.toScreen(Offset.Zero)
            val b = view.toScreen(Offset(f.width.toFloat(), f.height.toFloat()))
            clipRect(a.x, a.y, b.x, b.y) {
                withTransform({ transform(matrix) }) {
                    fun place(img: ImageBitmap, x: Int, y: Int, w: Int, h: Int) = drawImage(
                        img, dstOffset = IntOffset(x, y), dstSize = IntSize(w, h),
                        // Crisp pixels once each one covers a good part of the screen, smooth otherwise
                        filterQuality = if (view.scale > 1.8f) FilterQuality.None else FilterQuality.Low
                    )
                    image?.let { place(it, 0, 0, info.previewWidth * (info.fullWidth / info.previewWidth), info.previewHeight * (info.fullHeight / info.previewHeight)) }
                    detail?.takeIf { !comparing && it.params == params }?.let { place(it.image, it.x, it.y, it.w, it.h) }
                }
            }
            stroke?.let { (from, to) ->
                val width = radius * longEdge * view.scale * 2
                drawLine(Color(0x80FFFFFF), from, to, strokeWidth = width, cap = StrokeCap.Round)
                if (from == to) drawCircle(Color(0x80FFFFFF), radius = width / 2, center = from)
            }
            crop?.let { drawCrop(it, f, view) }
        }
        Histogram(histogram, Modifier.align(Alignment.TopEnd).padding(12.dp).size(112.dp, 44.dp))
        val label = status ?: when {
            comparing -> "Before editing"
            view.zoom > 1.01f -> "${(view.scale * 100).roundToInt()}%"
            else -> null
        }
        if (label != null) Surface(Modifier.align(Alignment.TopStart).padding(12.dp), color = Color(0xB3000000), shape = MaterialTheme.shapes.small) {
            Text(label, Modifier.padding(horizontal = 10.dp, vertical = 6.dp), style = MaterialTheme.typography.labelMedium)
        }
    }
}

/** The part of the crop frame a finger took hold of. */
private class CropGrip(val l: Boolean, val t: Boolean, val r: Boolean, val b: Boolean) {
    fun drag(from: CropBox, dx: Float, dy: Float, ratio: Float?): CropBox {
        if (l && t && r && b) {
            val x = dx.coerceIn(-from.left, 1f - from.right)
            val y = dy.coerceIn(-from.top, 1f - from.bottom)
            return CropBox(from.left + x, from.top + y, from.right + x, from.bottom + y)
        }
        var left = if (l) (from.left + dx).coerceIn(0f, from.right - LEAST) else from.left
        var right = if (r) (from.right + dx).coerceIn(from.left + LEAST, 1f) else from.right
        var top = if (t) (from.top + dy).coerceIn(0f, from.bottom - LEAST) else from.top
        var bottom = if (b) (from.bottom + dy).coerceIn(from.top + LEAST, 1f) else from.bottom
        if (ratio != null) {
            // Keep the shape: the larger move decides, and the opposite corner stays put
            var w = right - left
            var h = bottom - top
            if (w / ratio > h) h = w / ratio else w = h * ratio
            val roomX = if (l) from.right else 1f - from.left
            val roomY = if (t) from.bottom else 1f - from.top
            val shrink = minOf(1f, roomX / w, roomY / h)
            w *= shrink
            h *= shrink
            if (l) left = right - w else right = left + w
            if (t) top = bottom - h else bottom = top + h
        }
        return CropBox(left, top, right, bottom)
    }

    companion object {
        private const val LEAST = 0.08f

        fun at(p: Offset, box: CropBox, f: PictureFrame, view: Viewport, near: Float): CropGrip {
            val a = view.toScreen(Offset(box.left * f.width, box.top * f.height))
            val b = view.toScreen(Offset(box.right * f.width, box.bottom * f.height))
            val l = abs(p.x - a.x) < near
            val r = !l && abs(p.x - b.x) < near
            val t = abs(p.y - a.y) < near
            val d = !t && abs(p.y - b.y) < near
            return if (l || r || t || d) CropGrip(l, t, r, d) else CropGrip(true, true, true, true)
        }
    }
}

private fun DrawScope.drawCrop(box: CropBox, f: PictureFrame, view: Viewport) {
    val a = view.toScreen(Offset(box.left * f.width, box.top * f.height))
    val b = view.toScreen(Offset(box.right * f.width, box.bottom * f.height))
    val shade = Color(0x99000000)
    drawRect(shade, Offset.Zero, Size(size.width, a.y))
    drawRect(shade, Offset(0f, b.y), Size(size.width, size.height - b.y))
    drawRect(shade, Offset(0f, a.y), Size(a.x, b.y - a.y))
    drawRect(shade, Offset(b.x, a.y), Size(size.width - b.x, b.y - a.y))
    val line = Color(0xCCFFFFFF)
    drawRect(line, a, Size(b.x - a.x, b.y - a.y), style = Stroke(1.5.dp.toPx()))
    for (i in 1..2) { // thirds
        val x = a.x + (b.x - a.x) * i / 3
        val y = a.y + (b.y - a.y) * i / 3
        drawLine(Color(0x55FFFFFF), Offset(x, a.y), Offset(x, b.y), strokeWidth = 1f)
        drawLine(Color(0x55FFFFFF), Offset(a.x, y), Offset(b.x, y), strokeWidth = 1f)
    }
    for (corner in listOf(a, b, Offset(a.x, b.y), Offset(b.x, a.y))) drawCircle(Color.White, radius = 6.dp.toPx(), center = corner)
}

@Composable
private fun Histogram(bins: IntArray, modifier: Modifier) {
    Canvas(modifier.background(Color(0x80000000), MaterialTheme.shapes.small)) { drawHistogram(bins, 1f) }
}

internal fun DrawScope.drawHistogram(bins: IntArray, alpha: Float) {
    // Square root keeps the faint tail of stars visible next to the tall sky peak. Bin 0 is mostly
    // clipped shadow and would dwarf everything else.
    var peak = 1f
    for (c in 0..2) for (b in 1..254) peak = maxOf(peak, sqrt(bins[c * 256 + b].toFloat()))
    val colours = listOf(Color(0xFFE5705C), Color(0xFF6FBF84), Color(0xFF6E9FE0))
    for (c in 0..2) {
        val path = Path()
        for (b in 0..127) {
            val v = sqrt(maxOf(bins[c * 256 + b * 2], bins[c * 256 + b * 2 + 1]).toFloat()) / peak
            val x = size.width * b / 127f
            val y = size.height * (1f - 0.94f * v.coerceAtMost(1f))
            if (b == 0) path.moveTo(x, y) else path.lineTo(x, y)
        }
        drawPath(path, colours[c], alpha = alpha, style = Stroke(1.2.dp.toPx()))
    }
}
