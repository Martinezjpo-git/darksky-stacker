package com.darksky.stacker.ui.screens

import android.app.Activity
import android.content.Intent
import android.graphics.Bitmap
import androidx.activity.compose.LocalActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.Redo
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import com.darksky.stacker.cloud.CloudException
import com.darksky.stacker.cloud.CloudService
import com.darksky.stacker.cloud.rememberGoogleConnection
import com.darksky.stacker.data.ExportRequest
import com.darksky.stacker.data.Exporter
import com.darksky.stacker.data.LookStore
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.ENGINE_VERSION
import com.darksky.stacker.model.EditKey
import com.darksky.stacker.model.StackMode
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.nativeengine.EditorInfo
import com.darksky.stacker.nativeengine.NativeStackerEngine
import com.darksky.stacker.ui.editor.*
import kotlinx.coroutines.*
import java.io.File
import java.util.concurrent.Executors
import kotlin.math.roundToInt

// The native editor holds one picture. One thread for every call keeps open, render and close in order.
private val editorThread = Executors.newSingleThreadExecutor { Thread(it, "editor") }.asCoroutineDispatcher()

/**
 * @param work outlives this screen, so leaving it does not cut off an export or upload
 * @param say shows a short message, on whichever screen is open by then
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun EditorScreen(
    project: StackProject,
    repo: ProjectRepository,
    snackbar: SnackbarHostState,
    work: CoroutineScope,
    say: (String) -> Unit,
    onProjectChanged: ((StackProject) -> StackProject) -> Unit,
    onBack: () -> Unit
) {
    val context = LocalContext.current
    val activity = LocalActivity.current ?: return
    val google = rememberGoogleConnection(activity)
    val looks = remember { LookStore(context.filesDir) }
    val scope = rememberCoroutineScope()

    var info by remember { mutableStateOf<EditorInfo?>(null) }
    var missing by remember { mutableStateOf(false) }
    var auto by remember { mutableStateOf(AstroEditParams()) }
    var history by remember { mutableStateOf<EditHistory?>(null) }
    var preview by remember { mutableStateOf<ImageBitmap?>(null) }
    var before by remember { mutableStateOf<ImageBitmap?>(null) }
    var histogram by remember { mutableStateOf(IntArray(1024)) }
    var comparing by remember { mutableStateOf(false) }
    var starCount by remember { mutableIntStateOf(0) }
    var savedLooks by remember { mutableStateOf(emptyList<Pair<String, AstroEditParams>>()) }

    var tool by remember { mutableStateOf(Tool.LOOKS) }
    var layer by remember { mutableStateOf(LayerView.ALL) }
    var touch by remember { mutableStateOf(Touch.LOOK) }
    var healRadius by remember { mutableFloatStateOf(0.002f) }
    var aspect by remember { mutableStateOf<Float?>(null) }
    var naming by remember { mutableStateOf(false) }

    var exporting by remember { mutableStateOf(false) }
    var request by remember { mutableStateOf(ExportRequest()) }
    var status by remember { mutableStateOf<String?>(null) }
    var toPlace by remember { mutableStateOf<File?>(null) }

    var hasAi by remember { mutableStateOf(false) }
    var working by remember { mutableStateOf(false) }

    LaunchedEffect(project.id) {
        hasAi = withContext(Dispatchers.IO) { NativeStackerEngine.loadSkyNet(context) }
        savedLooks = withContext(Dispatchers.IO) { looks.load() }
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
        starCount = withContext(editorThread) { NativeStackerEngine.starCount() }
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
        snapshotFlow { h.now.with(EditKey.layer to layer.value) }.collect { p ->
            val bins = IntArray(1024)
            val slow = launch { delay(400); working = true }
            if (withContext(editorThread) { NativeStackerEngine.renderPreview(p, buffers[next], bins) }) {
                preview = images[next]
                histogram = bins
                next = (next + 1) % buffers.size
            }
            slow.cancel()
            working = false
        }
    }

    // Saves a moment after the last change, along with the picture for the project list
    LaunchedEffect(history?.now) {
        val h = history ?: return@LaunchedEffect
        delay(1500)
        val p = h.now
        val i = info ?: return@LaunchedEffect
        withContext(editorThread) {
            val (w, height) = NativeStackerEngine.frame(p, i.fullWidth, i.fullHeight).sizeFor(1200)
            val cover = Bitmap.createBitmap(w, height, Bitmap.Config.ARGB_8888)
            if (NativeStackerEngine.exportBitmap(p, 1200, cover, context.cacheDir.path)) {
                repo.coverFile(project.id).outputStream().use { cover.compress(Bitmap.CompressFormat.JPEG, 88, it) }
            }
            cover.recycle()
        }
        onProjectChanged { it.copy(editParams = p, autoEditParams = auto, engineVersion = ENGINE_VERSION) }
    }

    val placePicker = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val target = result.data?.data
        val file = toPlace
        toPlace = null
        if (result.resultCode == Activity.RESULT_OK && target != null && file != null) work.launch {
            val ok = withContext(Dispatchers.IO) { runCatching { Exporter(context.applicationContext).copyTo(file, target) }.isSuccess }
            say(if (ok) "Saved ${file.name}" else "The file could not be written there.")
        }
    }

    fun send(destination: Destination) {
        val i = info ?: return
        val p = history?.now ?: return
        val r = request
        exporting = false
        work.launch {
            status = "Preparing the picture"
            val meter = launch {
                while (true) {
                    delay(200)
                    status = "Rendering ${(NativeStackerEngine.exportProgress * 100).roundToInt()}%"
                }
            }
            val exporter = Exporter(context.applicationContext)
            try {
                // Runs to the end even if the screen is closed, so no half-written file is left behind
                val file = withContext(NonCancellable + editorThread) { exporter.render(project.name, i, p, r) }
                meter.cancelAndJoin()
                val service = when (destination) {
                    Destination.PHOTOS -> CloudService.PHOTOS
                    Destination.DRIVE -> CloudService.DRIVE
                    else -> null
                }
                when {
                    destination == Destination.GALLERY -> {
                        status = "Saving"
                        withContext(NonCancellable + Dispatchers.IO) { exporter.saveToGallery(file, r.format) }
                        say("Saved in ${if (r.format.mime.startsWith("image/")) "Pictures" else "Download"}/DarkSkyStacker")
                    }
                    destination == Destination.FILES -> {
                        toPlace = file
                        placePicker.launch(Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType(r.format.mime).putExtra(Intent.EXTRA_TITLE, file.name))
                    }
                    service != null && service in google.connected -> {
                        say(google.upload(service, file, r.format.mime) { status = "Uploading ${(it * 100).roundToInt()}%" })
                    }
                    else -> {
                        val app = when (service) {
                            CloudService.PHOTOS -> Exporter.GOOGLE_PHOTOS
                            CloudService.DRIVE -> Exporter.GOOGLE_DRIVE
                            null -> null
                        }
                        if (!exporter.share(activity, file, r.format.mime, app)) say("The ${service?.label ?: "chosen"} app is not on this phone.")
                    }
                }
            } catch (e: CloudException) {
                say(e.message ?: "The upload failed.")
            } catch (e: CancellationException) {
                throw e
            } catch (_: OutOfMemoryError) {
                say("Not enough memory for a picture this size. Pick a smaller one, or TIFF.")
            } catch (_: Exception) {
                say("Export failed. Check that there is enough free storage.")
            } finally {
                meter.cancel()
                status = null
            }
        }
    }

    fun balance(find: () -> Pair<Float, Float>?) {
        val h = history ?: return
        scope.launch {
            val gains = withContext(editorThread) { find() }
            if (gains == null) say("There was not enough to measure there.")
            else h.apply(h.now.with(EditKey.wbRed to gains.first, EditKey.wbBlue to gains.second))
        }
    }

    val i = info
    val h = history
    Scaffold(
        topBar = {
            TopAppBar(
                title = { },
                navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") } },
                actions = {
                    IconButton(onClick = { h?.undo() }, enabled = h?.canUndo == true) { Icon(Icons.AutoMirrored.Filled.Undo, contentDescription = "Undo") }
                    IconButton(onClick = { h?.redo() }, enabled = h?.canRedo == true) { Icon(Icons.AutoMirrored.Filled.Redo, contentDescription = "Redo") }
                    TextButton(onClick = { exporting = true }, enabled = i != null && status == null) { Text("Export") }
                }
            )
        },
        snackbarHost = { SnackbarHost(snackbar) }
    ) { padding ->
        BoxWithConstraints(Modifier.fillMaxSize().padding(padding)) {
            when {
                missing -> Text("The finished stack is missing. Stack this project again.", Modifier.align(Alignment.Center).padding(32.dp))
                i == null || h == null -> CircularProgressIndicator(Modifier.align(Alignment.Center))
                else -> {
                    val wide = maxWidth > maxHeight
                    val panelHeight = maxHeight * 0.44f
                    val cropping = tool == Tool.CROP
                    val view = remember(i) { Viewport() }
                    // While cropping, the whole turned picture is shown with the crop drawn on top
                    val shape = if (cropping) CropBox(0f, 0f, 1f, 1f).applyTo(h.now) else h.now
                    val frameKeys = AstroEditParams.FRAME_KEYS.map { shape[it] }
                    LaunchedEffect(frameKeys) { view.show(NativeStackerEngine.frame(shape, i.fullWidth, i.fullHeight)) }

                    val picture: @Composable (Modifier) -> Unit = { m ->
                        PictureView(
                            info = i,
                            view = view,
                            params = h.now.with(EditKey.layer to layer.value),
                            image = if (comparing) before ?: preview else preview,
                            comparing = comparing,
                            histogram = histogram,
                            status = status,
                            touch = if (cropping) Touch.CROP else touch,
                            healRadius = healRadius,
                            crop = if (cropping) CropBox.of(h.now) else null,
                            aspect = aspect,
                            renderThread = editorThread,
                            onHeal = { h.apply(h.now.withHeal(h.now.heal + it)) },
                            onPick = { at ->
                                touch = Touch.LOOK
                                balance { NativeStackerEngine.balanceFromPoint(h.now, at.x, at.y, maxOf(i.fullWidth, i.fullHeight) / 200f) }
                            },
                            onCrop = { box, done ->
                                h.now = box.applyTo(h.now)
                                if (done) h.commit()
                            },
                            modifier = m
                        )
                    }
                    val panel: @Composable (Modifier) -> Unit = { m ->
                        EditPanel(
                            tool = tool,
                            onTool = {
                                tool = it
                                touch = Touch.LOOK
                                if (it != Tool.STARS) layer = LayerView.ALL
                            },
                            hasGround = project.mode == StackMode.FREEZE_GROUND,
                            a = EditorActions(
                                history = h, auto = auto, starCount = starCount, hasAi = hasAi, working = working, histogram = histogram, savedLooks = savedLooks,
                                layer = layer, onLayer = { layer = it },
                                touch = touch, onTouch = { touch = it },
                                healRadius = healRadius, onHealRadius = { healRadius = it },
                                aspect = aspect,
                                onAspect = { ratio ->
                                    aspect = ratio
                                    if (ratio != null) {
                                        // The largest centred box of that shape
                                        val f = NativeStackerEngine.frame(CropBox(0f, 0f, 1f, 1f).applyTo(h.now), i.fullWidth, i.fullHeight)
                                        val relative = ratio * f.height / f.width
                                        val w = minOf(1f, relative)
                                        val tall = minOf(1f, 1f / relative)
                                        h.apply(CropBox((1 - w) / 2, (1 - tall) / 2, (1 + w) / 2, (1 + tall) / 2).applyTo(h.now))
                                    }
                                },
                                onBalanceFromStars = { balance { NativeStackerEngine.balanceFromStars(h.now) } },
                                onSaveLook = { naming = true },
                                onDeleteLook = { name ->
                                    savedLooks = savedLooks.filterNot { it.first == name }
                                    val all = savedLooks
                                    work.launch(Dispatchers.IO) { looks.save(all) }
                                },
                                onCompare = { on ->
                                    comparing = on
                                    if (on && before == null) scope.launch {
                                        val b = Bitmap.createBitmap(i.previewWidth, i.previewHeight, Bitmap.Config.ARGB_8888)
                                        if (withContext(editorThread) { NativeStackerEngine.renderPreview(AstroEditParams.UNEDITED, b, null) }) before = b.asImageBitmap()
                                    }
                                }
                            ),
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

                    if (exporting) ExportSheet(
                        frame = NativeStackerEngine.frame(h.now, i.fullWidth, i.fullHeight),
                        request = request,
                        connected = google.connected,
                        onRequest = { request = it },
                        onSend = ::send,
                        onConnect = { service ->
                            scope.launch {
                                try {
                                    google.connect(service)
                                } catch (e: CloudException) {
                                    exporting = false
                                    say(e.message ?: "Google sign-in failed.")
                                }
                            }
                        },
                        onDisconnect = {
                            work.launch {
                                google.disconnect()
                                say("Disconnected from Google")
                            }
                        },
                        onDismiss = { exporting = false }
                    )
                }
            }
        }
    }

    if (naming && h != null) {
        var name by remember { mutableStateOf("") }
        AlertDialog(
            onDismissRequest = { naming = false },
            title = { Text("Name this look") },
            text = { OutlinedTextField(value = name, onValueChange = { name = it.take(40) }, singleLine = true) },
            confirmButton = {
                TextButton(
                    onClick = {
                        savedLooks = savedLooks.filterNot { it.first == name.trim() } + (name.trim() to h.now.framedLike(AstroEditParams()))
                        val all = savedLooks
                        work.launch(Dispatchers.IO) { looks.save(all) }
                        naming = false
                    },
                    enabled = name.isNotBlank()
                ) { Text("Save") }
            },
            dismissButton = { TextButton(onClick = { naming = false }) { Text("Cancel") } }
        )
    }
}
