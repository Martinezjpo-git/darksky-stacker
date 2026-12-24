package com.darksky.stacker.ui.screens

import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.nativeengine.NativeStackerEngine
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.ceil
import kotlin.math.hypot

/** The mask as a small bitmap: tinted where there is sky. Painting changes pixels, drawing is one image. */
private class MaskCanvas(val width: Int, val height: Int) {
    private val sky = 0x5538BDF8
    private val pixels = IntArray(width * height)
    val bitmap: Bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
    private val history = ArrayDeque<IntArray>()
    var version by mutableIntStateOf(0)
        private set
    val canUndo: Boolean get() = version >= 0 && history.isNotEmpty()

    private fun changed() {
        bitmap.setPixels(pixels, 0, width, 0, 0, width, height)
        version++
    }

    fun remember() {
        history.addLast(pixels.copyOf())
        if (history.size > 20) history.removeFirst()
    }

    fun undo() {
        history.removeLastOrNull()?.copyInto(pixels)
        changed()
    }

    fun fill(isSky: (x: Int, y: Int) -> Boolean) {
        for (y in 0 until height) for (x in 0 until width) pixels[y * width + x] = if (isSky(x, y)) sky else 0
        changed()
    }

    /** A round brush dragged from a to b (cell units), so fast strokes leave no gaps. */
    fun stroke(a: Offset, b: Offset, radius: Float, paintSky: Boolean) {
        val steps = ceil(hypot(b.x - a.x, b.y - a.y) / (radius * 0.4f).coerceAtLeast(0.5f)).toInt().coerceAtLeast(1)
        for (i in 0..steps) {
            val t = i / steps.toFloat()
            val cx = a.x + (b.x - a.x) * t
            val cy = a.y + (b.y - a.y) * t
            for (y in (cy - radius).toInt().coerceAtLeast(0)..(cy + radius).toInt().coerceAtMost(height - 1)) {
                for (x in (cx - radius).toInt().coerceAtLeast(0)..(cx + radius).toInt().coerceAtMost(width - 1)) {
                    if (hypot(x + 0.5f - cx, y + 0.5f - cy) <= radius) pixels[y * width + x] = if (paintSky) sky else 0
                }
            }
        }
        changed()
    }

    fun values(): FloatArray = FloatArray(pixels.size) { if (pixels[it] != 0) 1f else 0f }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun SkyMaskPainterScreen(project: StackProject, repo: ProjectRepository, onSaved: () -> Unit, onBack: () -> Unit) {
    val context = LocalContext.current.applicationContext
    val scope = rememberCoroutineScope()
    var photo by remember { mutableStateOf<Bitmap?>(null) }
    var mask by remember { mutableStateOf<MaskCanvas?>(null) }
    var automatic by remember { mutableStateOf<FloatArray?>(null) }
    var failed by remember { mutableStateOf(false) }
    var paintSky by remember { mutableStateOf(false) }
    var brush by remember { mutableFloatStateOf(0.04f) } // radius as a share of the picture's width

    LaunchedEffect(project.id) {
        val frame = project.lightFrames.getOrNull(project.lightFrames.size / 2) ?: return@LaunchedEffect
        withContext(Dispatchers.IO) {
            val handle = NativeStackerEngine.decodeFrame(context, Uri.parse(frame.uriString), frame.displayName, halfSize = true)
            if (handle == NativeStackerEngine.NO_FRAME) {
                failed = true
                return@withContext
            }
            try {
                val preview = NativeStackerEngine.framePreview(handle, 1400)
                val (w, h) = NativeStackerEngine.frameSize(handle)
                val found = NativeStackerEngine.detectSkyMask(handle)
                val gridW = found?.width ?: if (w >= h) 512 else 512 * w / h
                val gridH = found?.height ?: (gridW * h / w)
                val canvas = MaskCanvas(gridW, gridH)
                val saved = if (project.hasCustomSkyMask) repo.loadSkyMaskUiGrid(project.id) else null
                when {
                    saved != null -> {
                        val (v, sw, sh) = saved
                        canvas.fill { x, y -> v[(y * sh / gridH) * sw + x * sw / gridW] > 0.5f }
                    }
                    found != null -> canvas.fill { x, y -> found.values[y * gridW + x] > 0.5f }
                    else -> canvas.fill { _, _ -> true }
                }
                withContext(Dispatchers.Main) {
                    automatic = found?.values
                    photo = preview
                    mask = canvas
                }
            } finally {
                NativeStackerEngine.freeFrame(handle)
            }
        }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Horizon") },
                navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") } },
                actions = {
                    IconButton(onClick = { mask?.undo() }, enabled = mask?.canUndo == true) { Icon(Icons.AutoMirrored.Filled.Undo, contentDescription = "Undo") }
                    TextButton(
                        enabled = mask != null,
                        onClick = {
                            mask?.let { m ->
                                scope.launch {
                                    withContext(Dispatchers.IO) { repo.saveSkyMaskUiGrid(project.id, m.values(), m.width, m.height) }
                                    onSaved()
                                }
                            }
                        }
                    ) { Text("Save") }
                }
            )
        }
    ) { padding ->
        Column(Modifier.fillMaxSize().padding(padding)) {
            Text(
                "Blue is sky and will be aligned on the stars. Everything else stays still.",
                Modifier.padding(horizontal = 16.dp, vertical = 8.dp),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            BoxWithConstraints(Modifier.weight(1f).fillMaxWidth().background(Color.Black), contentAlignment = Alignment.Center) {
                val p = photo
                val m = mask
                when {
                    failed -> Text("This photo could not be read.")
                    p == null || m == null -> CircularProgressIndicator()
                    else -> {
                        // The largest box with the photo's own proportions, so nothing is stretched
                        val ratio = p.width.toFloat() / p.height
                        val fit = if (maxWidth / maxHeight > ratio) Modifier.fillMaxHeight().aspectRatio(ratio, matchHeightConstraintsFirst = true) else Modifier.fillMaxWidth().aspectRatio(ratio)
                        var finger by remember { mutableStateOf<Offset?>(null) }
                        val image = remember(p) { p.asImageBitmap() }
                        Canvas(
                            fit.pointerInput(m) {
                                awaitEachGesture {
                                    val down = awaitFirstDown()
                                    val toCells = { o: Offset -> Offset(o.x / size.width * m.width, o.y / size.height * m.height) }
                                    m.remember()
                                    var last = down.position
                                    m.stroke(toCells(last), toCells(last), brush * m.width, paintSky)
                                    finger = last
                                    while (true) {
                                        val change = awaitPointerEvent().changes.firstOrNull { it.id == down.id } ?: break
                                        if (!change.pressed) break
                                        if (change.positionChanged()) {
                                            m.stroke(toCells(last), toCells(change.position), brush * m.width, paintSky)
                                            last = change.position
                                            finger = last
                                            change.consume()
                                        }
                                    }
                                    finger = null
                                }
                            }
                        ) {
                            val whole = IntSize(size.width.toInt(), size.height.toInt())
                            drawImage(image, dstSize = whole)
                            if (m.version >= 0) drawImage(m.bitmap.asImageBitmap(), dstSize = whole, filterQuality = FilterQuality.Low) // reading version redraws on every stroke
                            finger?.let { drawCircle(Color.White, radius = brush * size.width, center = it, style = Stroke(1.5.dp.toPx())) }
                        }
                    }
                }
            }
            Column(Modifier.padding(16.dp).navigationBarsPadding(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                SingleChoiceSegmentedButtonRow(Modifier.fillMaxWidth()) {
                    SegmentedButton(selected = !paintSky, onClick = { paintSky = false }, shape = SegmentedButtonDefaults.itemShape(0, 2)) { Text("Paint ground") }
                    SegmentedButton(selected = paintSky, onClick = { paintSky = true }, shape = SegmentedButtonDefaults.itemShape(1, 2)) { Text("Paint sky") }
                }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Brush", Modifier.width(56.dp), style = MaterialTheme.typography.bodyMedium)
                    Slider(value = brush, onValueChange = { brush = it }, valueRange = 0.008f..0.15f, modifier = Modifier.weight(1f))
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    automatic?.let { auto ->
                        TextButton(onClick = { mask?.run { remember(); fill { x, y -> auto[y * width + x] > 0.5f } } }) { Text("Reset to automatic") }
                    }
                    TextButton(onClick = { mask?.run { remember(); fill { _, _ -> true } } }) { Text("All sky") }
                }
            }
        }
    }
}
