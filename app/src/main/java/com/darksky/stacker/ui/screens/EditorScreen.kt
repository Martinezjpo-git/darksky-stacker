package com.darksky.stacker.ui.screens

import android.content.Intent
import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.Redo
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.darksky.stacker.data.Exporter
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.ENGINE_VERSION
import com.darksky.stacker.model.StackMode
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.nativeengine.EditorInfo
import com.darksky.stacker.nativeengine.NativeStackerEngine
import com.darksky.stacker.ui.components.Curve
import com.darksky.stacker.ui.components.Dial
import com.darksky.stacker.ui.components.SwitchRow
import kotlinx.coroutines.*
import java.util.concurrent.Executors
import kotlin.math.roundToInt
import kotlin.math.sqrt

// The native editor holds one picture. One thread for every call keeps open, render and close in order.
private val editorThread = Executors.newSingleThreadExecutor { Thread(it, "editor") }.asCoroutineDispatcher()

/** Undo history. Dragging a dial changes [now] continuously; [commit] marks the end of one edit. */
private class EditHistory(start: AstroEditParams) {
    var now by mutableStateOf(start)
    private var past by mutableStateOf(listOf(start))
    private var future by mutableStateOf(emptyList<AstroEditParams>())
    val canUndo: Boolean get() = past.size > 1
    val canRedo: Boolean get() = future.isNotEmpty()

    fun commit() {
        if (past.last() == now) return
        past = (past + now).takeLast(60)
        future = emptyList()
    }

    fun apply(p: AstroEditParams) {
        now = p
        commit()
    }

    fun undo() {
        if (!canUndo) return
        future = future + past.last()
        past = past.dropLast(1)
        now = past.last()
    }

    fun redo() {
        val next = future.lastOrNull() ?: return
        future = future.dropLast(1)
        past = past + next
        now = next
    }
}

/** What part of the full-resolution picture is on screen. */
private class Viewport(val info: EditorInfo) {
    var screen by mutableStateOf(IntSize.Zero)
    var zoom by mutableFloatStateOf(1f)
    var center by mutableStateOf(Offset(info.fullWidth / 2f, info.fullHeight / 2f))

    private val fit: Float get() = if (screen.width == 0) 1f else minOf(screen.width / info.fullWidth.toFloat(), screen.height / info.fullHeight.toFloat())

    /** Screen pixels per picture pixel */
    val scale: Float get() = fit * zoom

    fun transform(around: Offset, pan: Offset, factor: Float) {
        val before = scale
        val anchor = center + (around - middle()) / before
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
        val hw = screen.width / 2f / scale
        val hh = screen.height / 2f / scale
        return Offset(
            if (hw * 2 >= info.fullWidth) info.fullWidth / 2f else c.x.coerceIn(hw, info.fullWidth - hw),
            if (hh * 2 >= info.fullHeight) info.fullHeight / 2f else c.y.coerceIn(hh, info.fullHeight - hh)
        )
    }

    fun toScreen(x: Float, y: Float): Offset = (Offset(x, y) - center) * scale + middle()
}

/** A sharp render of the visible part, valid only for the settings it was made with. */
private class Detail(val image: ImageBitmap, val x: Int, val y: Int, val w: Int, val h: Int, val params: AstroEditParams)

private class DialSpec(
    val label: String,
    val range: ClosedFloatingPointRange<Float>,
    val curve: Curve,
    val get: (AstroEditParams) -> Float,
    val set: (AstroEditParams, Float) -> AstroEditParams,
    val format: (Float) -> String
)

private fun percent(v: Float) = "${(v * 100).roundToInt()}%"
private fun signed(v: Float) = "%+.2f".format(v)

private val lightDials = listOf(
    DialSpec("Stretch", 0f..100f, Curve.FINE_LOW, { it.asinhStretch }, { p, v -> p.copy(asinhStretch = v) }, { "%.1f".format(it) }),
    DialSpec("Exposure", -3f..4f, Curve.FINE_CENTER, { it.exposure }, { p, v -> p.copy(exposure = v) }, { "%+.2f EV".format(it) }),
    DialSpec("Black point", 0f..0.1f, Curve.FINE_LOW, { it.blackPoint }, { p, v -> p.copy(blackPoint = v) }, { "%.2f%%".format(it * 100) }),
    DialSpec("Midtones", 0.35f..2.5f, Curve.LINEAR, { it.midtoneGamma }, { p, v -> p.copy(midtoneGamma = v) }, { "%.2f".format(it) }),
    DialSpec("Contrast", -0.5f..0.8f, Curve.FINE_CENTER, { it.contrast }, { p, v -> p.copy(contrast = v) }, ::signed),
    DialSpec("Protect bright stars", 0f..1f, Curve.LINEAR, { it.highlightProtect }, { p, v -> p.copy(highlightProtect = v) }, ::percent)
)
private val skyDials = listOf(
    DialSpec("Remove light pollution", 0f..1f, Curve.LINEAR, { it.lightPollution }, { p, v -> p.copy(lightPollution = v) }, ::percent),
    DialSpec("Smoothness of removal", 0f..1f, Curve.LINEAR, { it.lpGridSmoothness }, { p, v -> p.copy(lpGridSmoothness = v) }, ::percent),
    DialSpec("Lift nebulae and dust", 0f..1f, Curve.LINEAR, { it.nebulaHazeBoost }, { p, v -> p.copy(nebulaHazeBoost = v) }, ::percent)
)
private val starDials = listOf(
    DialSpec("Shrink stars", 0f..1f, Curve.LINEAR, { it.starReduction }, { p, v -> p.copy(starReduction = v) }, ::percent),
    DialSpec("Sharpen stars", 0f..1f, Curve.LINEAR, { it.deconvStrength }, { p, v -> p.copy(deconvStrength = v) }, ::percent),
    DialSpec("Star blur to undo", 0.6f..6f, Curve.FINE_LOW, { it.deconvRadius }, { p, v -> p.copy(deconvRadius = v) }, { "%.1f px".format(it) }),
    DialSpec("Sharpening passes", 0f..12f, Curve.LINEAR, { it.deconvIterations.toFloat() }, { p, v -> p.copy(deconvIterations = v.roundToInt()) }, { "${it.roundToInt()}" }),
    DialSpec("Trail correction", 0f..0.85f, Curve.LINEAR, { it.deconvEllipticity }, { p, v -> p.copy(deconvEllipticity = v) }, ::percent),
    DialSpec("Trail direction", 0f..180f, Curve.LINEAR, { it.deconvAngleDeg }, { p, v -> p.copy(deconvAngleDeg = v) }, { "${it.roundToInt()}°" })
)
private val colourDials = listOf(
    DialSpec("Saturation", 0f..2.5f, Curve.LINEAR, { it.saturation }, { p, v -> p.copy(saturation = v) }, ::percent),
    DialSpec("Temperature", -1f..1f, Curve.FINE_CENTER, { it.temperature }, { p, v -> p.copy(temperature = v) }, ::signed),
    DialSpec("Tint", -1f..1f, Curve.FINE_CENTER, { it.tint }, { p, v -> p.copy(tint = v) }, ::signed),
    DialSpec("Remove green cast", 0f..1f, Curve.LINEAR, { it.scnrGreen }, { p, v -> p.copy(scnrGreen = v) }, ::percent)
)
private val noiseDials = listOf(
    DialSpec("Colour noise", 0f..1f, Curve.LINEAR, { it.chromaDenoise }, { p, v -> p.copy(chromaDenoise = v) }, ::percent),
    DialSpec("Grain", 0f..1f, Curve.LINEAR, { it.lumaDenoise }, { p, v -> p.copy(lumaDenoise = v) }, ::percent)
)
private val groundDials = listOf(
    DialSpec("Foreground brightness", -2f..4f, Curve.FINE_CENTER, { it.groundLift }, { p, v -> p.copy(groundLift = v) }, { "%+.2f EV".format(it) })
)

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun EditorScreen(
    project: StackProject,
    repo: ProjectRepository,
    onProjectChanged: ((StackProject) -> StackProject) -> Unit,
    onBack: () -> Unit
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val snackbar = remember { SnackbarHostState() }
    var info by remember { mutableStateOf<EditorInfo?>(null) }
    var missing by remember { mutableStateOf(false) }
    var auto by remember { mutableStateOf(AstroEditParams()) }
    var history by remember { mutableStateOf<EditHistory?>(null) }
    var preview by remember { mutableStateOf<ImageBitmap?>(null) }
    var before by remember { mutableStateOf<ImageBitmap?>(null) }
    var histogram by remember { mutableStateOf(IntArray(1024)) }
    var comparing by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf<String?>(null) }

    LaunchedEffect(project.id) {
        val opened = withContext(editorThread) { NativeStackerEngine.openEditor(repo.getWorkDir(project.id).path) }
        if (opened == null) {
            missing = true
            return@LaunchedEffect
        }
        // A new stack, or one edited with the previous engine, gets settings measured from the picture
        val stored = project.autoEditParams.takeIf { project.engineVersion == ENGINE_VERSION }
        auto = stored ?: withContext(editorThread) { NativeStackerEngine.autoParams() } ?: AstroEditParams()
        history = EditHistory(if (stored != null) project.editParams else auto)
        info = opened
    }
    DisposableEffect(project.id) {
        onDispose {
            history?.let { h -> onProjectChanged { it.copy(editParams = h.now, autoEditParams = auto, engineVersion = ENGINE_VERSION) } }
            CoroutineScope(editorThread).launch { NativeStackerEngine.closeEditor() }
        }
    }

    // Renders as fast as the engine allows while a dial moves; positions it cannot keep up with are skipped.
    LaunchedEffect(info) {
        val i = info ?: return@LaunchedEffect
        val h = history ?: return@LaunchedEffect
        // Three buffers: the screen may still be reading the last two while the next one is drawn
        val buffers = List(3) { Bitmap.createBitmap(i.previewWidth, i.previewHeight, Bitmap.Config.ARGB_8888) }
        val images = buffers.map { it.asImageBitmap() }
        var next = 0
        snapshotFlow { h.now }.collect { p ->
            val bins = IntArray(1024)
            if (withContext(editorThread) { NativeStackerEngine.renderPreview(p, buffers[next], bins) }) {
                preview = images[next]
                histogram = bins
                next = (next + 1) % buffers.size
            }
        }
    }

    // Saves a moment after the last change, along with the picture for the project list
    LaunchedEffect(history?.now) {
        val h = history ?: return@LaunchedEffect
        delay(1500)
        val p = h.now
        val i = info ?: return@LaunchedEffect
        withContext(editorThread) {
            val cover = Bitmap.createBitmap(i.previewWidth, i.previewHeight, Bitmap.Config.ARGB_8888)
            if (NativeStackerEngine.renderPreview(p, cover, null)) {
                repo.coverFile(project.id).outputStream().use { cover.compress(Bitmap.CompressFormat.JPEG, 88, it) }
            }
            cover.recycle()
        }
        onProjectChanged { it.copy(editParams = p, autoEditParams = auto, engineVersion = ENGINE_VERSION) }
    }

    fun export(label: String, share: Boolean, write: (Exporter, EditorInfo, AstroEditParams) -> Uri) {
        val i = info ?: return
        val p = history?.now ?: return
        scope.launch {
            busy = label
            // Runs to the end even if the screen is closed, so no half-written file is left in the gallery
            val result = withContext(NonCancellable + editorThread) {
                try {
                    Result.success(write(Exporter(context.applicationContext), i, p))
                } catch (e: Exception) {
                    Result.failure(e)
                } catch (e: OutOfMemoryError) {
                    Result.failure(e)
                }
            }
            busy = null
            val uri = result.getOrNull()
            when {
                uri == null && result.exceptionOrNull() is OutOfMemoryError -> snackbar.showSnackbar("Not enough memory for the full-size JPEG. Close other apps, or export the TIFF.")
                uri == null -> snackbar.showSnackbar("Export failed. Check that there is enough free storage.")
                share -> shareImage(context, uri)
                snackbar.showSnackbar("Saved to Pictures/DarkSkyStacker", actionLabel = "Share") == SnackbarResult.ActionPerformed -> shareImage(context, uri)
            }
        }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { },
                navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") } },
                actions = {
                    IconButton(onClick = { history?.undo() }, enabled = history?.canUndo == true) { Icon(Icons.AutoMirrored.Filled.Undo, contentDescription = "Undo") }
                    IconButton(onClick = { history?.redo() }, enabled = history?.canRedo == true) { Icon(Icons.AutoMirrored.Filled.Redo, contentDescription = "Redo") }
                    ExportButton(
                        enabled = info != null && busy == null,
                        onJpeg = { export("Saving the JPEG", false) { e, i, p -> e.jpeg(project.name, i, p) } },
                        onTiff = { export("Saving the TIFF", false) { e, _, p -> e.tiff16(project.name, p) } },
                        onShare = { export("Preparing to share", true) { e, i, p -> e.jpeg(project.name, i, p) } }
                    )
                }
            )
        },
        snackbarHost = { SnackbarHost(snackbar) }
    ) { padding ->
        val i = info
        val h = history
        BoxWithConstraints(Modifier.fillMaxSize().padding(padding)) {
            when {
                missing -> Text("The finished stack is missing. Stack this project again.", Modifier.align(Alignment.Center).padding(32.dp))
                i == null || h == null -> CircularProgressIndicator(Modifier.align(Alignment.Center))
                else -> {
                    val wide = maxWidth > maxHeight
                    val panelHeight = maxHeight * 0.44f
                    val picture: @Composable (Modifier) -> Unit = { m ->
                        PictureView(i, h.now, if (comparing) before ?: preview else preview, comparing, histogram, busy, m)
                    }
                    val panel: @Composable (Modifier) -> Unit = { m ->
                        EditPanel(
                            history = h,
                            auto = auto,
                            hasGround = project.mode == StackMode.FREEZE_GROUND,
                            onCompare = { on ->
                                comparing = on
                                if (on && before == null) scope.launch {
                                    val b = Bitmap.createBitmap(i.previewWidth, i.previewHeight, Bitmap.Config.ARGB_8888)
                                    if (withContext(editorThread) { NativeStackerEngine.renderPreview(AstroEditParams.UNEDITED, b, null) }) before = b.asImageBitmap()
                                }
                            },
                            modifier = m
                        )
                    }
                    if (wide) Row(Modifier.fillMaxSize()) {
                        picture(Modifier.weight(1f).fillMaxHeight())
                        panel(Modifier.width(360.dp).fillMaxHeight())
                    } else Column(Modifier.fillMaxSize()) {
                        picture(Modifier.weight(1f).fillMaxWidth())
                        panel(Modifier.height(panelHeight).fillMaxWidth())
                    }
                }
            }
        }
    }
}

private fun shareImage(context: android.content.Context, uri: Uri) {
    val send = Intent(Intent.ACTION_SEND).setType("image/*").putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    context.startActivity(Intent.createChooser(send, null))
}

@Composable
private fun ExportButton(enabled: Boolean, onJpeg: () -> Unit, onTiff: () -> Unit, onShare: () -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box {
        TextButton(onClick = { open = true }, enabled = enabled) { Text("Export") }
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            DropdownMenuItem(text = { Text("JPEG, full size") }, onClick = { open = false; onJpeg() })
            DropdownMenuItem(text = { Text("16-bit TIFF, for Lightroom or Photoshop") }, onClick = { open = false; onTiff() })
            DropdownMenuItem(text = { Text("Share JPEG") }, onClick = { open = false; onShare() })
        }
    }
}

/** The picture with pinch zoom. Zoomed in, the visible part is re-rendered from the full-resolution stack. */
@Composable
private fun PictureView(info: EditorInfo, params: AstroEditParams, image: ImageBitmap?, comparing: Boolean, histogram: IntArray, busy: String?, modifier: Modifier) {
    val view = remember(info) { Viewport(info) }
    var detail by remember(info) { mutableStateOf<Detail?>(null) }

    LaunchedEffect(view, params, view.center, view.zoom, view.screen) {
        val s = view.scale
        if (view.screen.width == 0 || s <= info.previewWidth / info.fullWidth.toFloat() * 1.05f) {
            detail = null
            return@LaunchedEffect
        }
        delay(150) // wait for the fingers to settle
        val reduce = (1f / s).toInt().coerceAtLeast(1)
        val halfW = view.screen.width / 2f / s
        val halfH = view.screen.height / 2f / s
        val x0 = ((view.center.x - halfW).toInt().coerceAtLeast(0) / reduce) * reduce
        val y0 = ((view.center.y - halfH).toInt().coerceAtLeast(0) / reduce) * reduce
        val cols = ((view.center.x + halfW).toInt() + reduce).coerceAtMost(info.fullWidth).minus(x0) / reduce
        val rows = ((view.center.y + halfH).toInt() + reduce).coerceAtMost(info.fullHeight).minus(y0) / reduce
        if (cols < 1 || rows < 1) return@LaunchedEffect
        val bitmap = Bitmap.createBitmap(cols, rows, Bitmap.Config.ARGB_8888)
        val ok = withContext(editorThread) { NativeStackerEngine.renderRegion(params, x0, y0, cols * reduce, rows * reduce, reduce, bitmap) }
        if (ok) detail = Detail(bitmap.asImageBitmap(), x0, y0, cols * reduce, rows * reduce, params)
    }

    Box(modifier.background(Color.Black).clipToBounds().onSizeChanged { view.screen = it }) {
        Canvas(
            Modifier
                .fillMaxSize()
                .pointerInput(view) { detectTapGestures(onDoubleTap = { view.toggle(it) }) }
                .pointerInput(view) { detectTransformGestures { centroid, pan, zoom, _ -> view.transform(centroid, pan, zoom) } }
        ) {
            fun place(img: ImageBitmap, x: Int, y: Int, w: Int, h: Int) {
                val a = view.toScreen(x.toFloat(), y.toFloat())
                val b = view.toScreen((x + w).toFloat(), (y + h).toFloat())
                val left = a.x.roundToInt()
                val top = a.y.roundToInt()
                drawImage(
                    img,
                    dstOffset = IntOffset(left, top),
                    dstSize = IntSize((b.x.roundToInt() - left).coerceAtLeast(1), (b.y.roundToInt() - top).coerceAtLeast(1)),
                    // Crisp pixels once each one covers a good part of the screen, smooth otherwise
                    filterQuality = if (view.scale > 1.8f) FilterQuality.None else FilterQuality.Low
                )
            }
            image?.let { place(it, 0, 0, info.previewWidth * (info.fullWidth / info.previewWidth), info.previewHeight * (info.fullHeight / info.previewHeight)) }
            detail?.takeIf { !comparing && it.params == params }?.let { place(it.image, it.x, it.y, it.w, it.h) }
        }
        Histogram(histogram, Modifier.align(Alignment.TopEnd).padding(12.dp).size(112.dp, 44.dp))
        val label = busy ?: when {
            comparing -> "Before editing"
            view.zoom > 1.01f -> "${(view.scale * 100).roundToInt()}%"
            else -> null
        }
        if (label != null) {
            Surface(Modifier.align(Alignment.TopStart).padding(12.dp), color = Color(0xB3000000), shape = MaterialTheme.shapes.small) {
                Row(Modifier.padding(horizontal = 10.dp, vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                    if (busy != null) {
                        CircularProgressIndicator(Modifier.size(14.dp), strokeWidth = 2.dp)
                        Spacer(Modifier.width(8.dp))
                    }
                    Text(label, style = MaterialTheme.typography.labelMedium)
                }
            }
        }
    }
}

@Composable
private fun Histogram(bins: IntArray, modifier: Modifier) {
    Canvas(modifier.background(Color(0x80000000), MaterialTheme.shapes.small)) {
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
            drawPath(path, colours[c], style = Stroke(1.2.dp.toPx()))
        }
    }
}

@Composable
private fun EditPanel(history: EditHistory, auto: AstroEditParams, hasGround: Boolean, onCompare: (Boolean) -> Unit, modifier: Modifier) {
    var tab by remember { mutableIntStateOf(0) }
    val tabs = remember(hasGround) {
        buildList {
            add("Light" to lightDials)
            add("Sky" to skyDials)
            add("Stars" to starDials)
            add("Colour" to colourDials)
            add("Noise" to noiseDials)
            if (hasGround) add("Ground" to groundDials)
        }
    }
    val p = history.now
    Surface(modifier, color = MaterialTheme.colorScheme.surfaceContainerLow) {
        Column {
            Row(
                Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 12.dp, vertical = 6.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                HoldButton("Hold to compare", onCompare)
                val looks = listOf(
                    "Auto" to auto,
                    "Milky Way" to AstroEditParams.milkyWayCrispPreset(auto),
                    "Nebula" to AstroEditParams.deepNebulaPreset(auto),
                    "Natural" to AstroEditParams.naturalDarkSkyPreset(auto)
                )
                looks.forEach { (name, look) -> FilterChip(selected = p == look, onClick = { history.apply(look) }, label = { Text(name) }) }
            }
            ScrollableTabRow(selectedTabIndex = tab.coerceAtMost(tabs.lastIndex), edgePadding = 8.dp, containerColor = Color.Transparent) {
                tabs.forEachIndexed { i, (name, _) -> Tab(selected = tab == i, onClick = { tab = i }, text = { Text(name) }) }
            }
            // key: each tab starts at its own top instead of inheriting the last one's scroll position
            key(tab) {
                Column(
                    Modifier.fillMaxWidth().weight(1f).verticalScroll(rememberScrollState()).padding(horizontal = 20.dp, vertical = 12.dp).navigationBarsPadding(),
                    verticalArrangement = Arrangement.spacedBy(4.dp)
                ) {
                    tabs[tab.coerceAtMost(tabs.lastIndex)].second.forEach { d ->
                        val v = d.get(p)
                        Dial(d.label, v, d.range, d.format(v), default = d.get(auto), curve = d.curve, onFinished = history::commit) { history.now = d.set(history.now, it) }
                    }
                    when (tabs[tab.coerceAtMost(tabs.lastIndex)].first) {
                        "Stars" -> Note("Zoom in to judge sharpening. At fit-to-screen the change is smaller than a pixel.")
                        "Noise" -> Note("Double-tap the picture to see real pixels while you set these.")
                        "Colour" -> SwitchRow("Neutral sky background", "Balances red, green and blue in the darkest sky", p.autoNeutralizeBg) {
                            history.apply(p.copy(autoNeutralizeBg = it))
                        }
                        "Light" -> Note("Double-tap a dial's name to put it back to automatic.")
                    }
                }
            }
        }
    }
}

@Composable
private fun Note(text: String) = Text(text, Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)

@Composable
private fun HoldButton(label: String, onHold: (Boolean) -> Unit) {
    val hold by rememberUpdatedState(onHold)
    Surface(
        Modifier.pointerInput(Unit) {
            detectTapGestures(onPress = {
                hold(true)
                tryAwaitRelease()
                hold(false)
            })
        },
        color = MaterialTheme.colorScheme.secondaryContainer,
        shape = MaterialTheme.shapes.small
    ) { Text(label, Modifier.padding(horizontal = 12.dp, vertical = 7.dp), style = MaterialTheme.typography.labelLarge) }
}
