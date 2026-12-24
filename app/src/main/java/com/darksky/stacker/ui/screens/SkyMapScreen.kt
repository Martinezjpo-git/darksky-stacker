package com.darksky.stacker.ui.screens

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Paint
import android.hardware.SensorManager
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.core.CameraSelector
import androidx.camera.core.Preview
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.compose.animation.core.*
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Explore
import androidx.compose.material.icons.filled.MyLocation
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.LocalLifecycleOwner
import com.darksky.stacker.skymap.*
import com.darksky.stacker.ui.theme.ReadoutStyle
import kotlinx.coroutines.delay
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.time.format.FormatStyle
import kotlin.math.*

/** Everything on the map, turned into directions once per time step so drawing only has to project. */
private class SkyScene(place: Place, timeMs: Long) {
    private val frame = SkyFrame(place.latitudeDeg, place.longitudeDeg, timeMs)
    val objects = (AstronomyEngine.catalogObjects + AstronomyEngine.computeSolarSystemObjects(timeMs)).map { it to frame.direction(it.raHours, it.decDeg) }
    val lines = AstronomyEngine.constellationLines.map { Triple(it.name, frame.direction(it.ra1, it.dec1), frame.direction(it.ra2, it.dec2)) }
    val lineStars = AstronomyEngine.constellationStars.map { (ra, dec) -> frame.direction(ra, dec) }
    val milkyWay = AstronomyEngine.milkyWay.map { Triple(frame.direction(it[0], it[1]), it[2], it[3]) }
    val core = frame.direction(NightPlanner.CORE_RA, NightPlanner.CORE_DEC)
}

private val horizon = (0..360 step 5).map { SkyVector.fromHorizontal(it.toDouble(), 0.0) }
private val cardinals = listOf("N", "NE", "E", "SE", "S", "SW", "W", "NW").mapIndexed { i, s -> s to SkyVector.fromHorizontal(i * 45.0, 0.0) }
private val deepSky = setOf(SkyObjectType.GALAXY, SkyObjectType.NEBULA, SkyObjectType.CLUSTER)

/** Vertical field of view of the back camera held upright, in degrees. */
private fun cameraFieldOfView(context: Context): Double = runCatching {
    val manager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
    val id = manager.cameraIdList.first { manager.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_BACK }
    val c = manager.getCameraCharacteristics(id)
    val focal = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)!!.first()
    val sensor = c.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE)!!
    Math.toDegrees(2 * atan(max(sensor.width, sensor.height) / (2.0 * focal)))
}.getOrDefault(73.0)

@Composable
fun SkyMapScreen() {
    val context = LocalContext.current
    val controller = remember { SkySensorController(context) }
    val sensors by controller.state.collectAsState()
    val place by SkyLocation.place.collectAsState()

    var camera by remember { mutableStateOf(false) }
    var following by remember { mutableStateOf(controller.hasCompass) }
    var manualAz by remember { mutableDoubleStateOf(180.0) }
    var manualAlt by remember { mutableDoubleStateOf(35.0) }
    var fov by remember { mutableFloatStateOf(65f) }
    var nudge by remember { mutableFloatStateOf(0f) }
    var showLines by remember { mutableStateOf(true) }
    var showDeepSky by remember { mutableStateOf(true) }
    var calibrating by remember { mutableStateOf(false) }
    var hoursAhead by remember { mutableFloatStateOf(0f) }
    var now by remember { mutableLongStateOf(System.currentTimeMillis()) }
    val cameraFov = remember { cameraFieldOfView(context) }

    fun granted(p: String) = ContextCompat.checkSelfPermission(context, p) == PackageManager.PERMISSION_GRANTED
    val askCamera = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { camera = it }
    val askLocation = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { SkyLocation.refresh(context) }

    DisposableEffect(controller) {
        SkyLocation.load(context)
        SkyLocation.refresh(context)
        controller.start()
        onDispose { controller.stop() }
    }
    LaunchedEffect(place) { controller.setPlace(place) }
    LaunchedEffect(Unit) {
        while (true) {
            delay(10_000)
            now = System.currentTimeMillis()
        }
    }

    val time = now + (hoursAhead * 3_600_000L).toLong()
    val scene = remember(place, time / 10_000) { SkyScene(place, time) }
    val measured = sensors.basis
    val live = following && measured != null
    val view = measured?.takeIf { following }?.turned(nudge.toDouble()) ?: ViewBasis.looking(manualAz, manualAlt)
    val pointing = view.forward.toHorizontal()
    val target = scene.objects
        .filter { showDeepSky || it.first.type !in deepSky }
        .maxByOrNull { it.second.dot(view.forward) }
        ?.takeIf { it.second.dot(view.forward) > cos(Math.toRadians(8.0)) }

    Box(Modifier.fillMaxSize().background(Color(0xFF05070C))) {
        if (camera) {
            CameraView()
            Box(Modifier.fillMaxSize().background(Color(0x40000000)))
        }
        SkyCanvas(
            scene, view, camera, if (camera) cameraFov else fov.toDouble(), showLines, showDeepSky, target?.first?.id,
            Modifier.fillMaxSize().pointerInput(Unit) {
                detectTransformGestures { _, pan, zoom, _ ->
                    if (zoom != 1f) fov = (fov / zoom).coerceIn(20f, 110f)
                    if (pan != Offset.Zero) {
                        if (following && controller.state.value.basis != null) {
                            // Dragging takes over from the compass, starting where it was pointing
                            controller.state.value.basis?.turned(nudge.toDouble())?.forward?.toHorizontal()?.let {
                                manualAz = it.azimuthDeg
                                manualAlt = it.altitudeDeg
                            }
                            following = false
                        }
                        val perPixel = fov / size.width
                        manualAz = (manualAz - pan.x * perPixel / cos(Math.toRadians(manualAlt)).coerceAtLeast(0.2) + 360) % 360
                        manualAlt = (manualAlt + pan.y * perPixel).coerceIn(-60.0, 89.0)
                    }
                }
            }
        )

        Row(Modifier.fillMaxWidth().padding(12.dp), verticalAlignment = Alignment.Top) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Plate {
                    Text("${pointing.azimuthDeg.roundToInt() % 360}° ${compassPoint(pointing.azimuthDeg)}   ${pointing.altitudeDeg.roundToInt()}° up", style = ReadoutStyle)
                    target?.let { (o, v) ->
                        val h = v.toHorizontal()
                        Text(o.commonName, style = MaterialTheme.typography.titleMedium)
                        Text(
                            if (h.altitudeDeg < 0) "${o.type.label}, below the horizon" else "${o.type.label}, ${h.altitudeDeg.roundToInt()}° up",
                            style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
                if (live && sensors.needsCalibration) {
                    Surface(onClick = { calibrating = true }, color = MaterialTheme.colorScheme.errorContainer, shape = MaterialTheme.shapes.small) {
                        Text("The compass is unsure. Tap to calibrate", Modifier.padding(horizontal = 12.dp, vertical = 8.dp), style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
            FilledTonalIconButton(onClick = {
                if (granted(Manifest.permission.ACCESS_FINE_LOCATION)) SkyLocation.refresh(context)
                else askLocation.launch(arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION))
            }) { Icon(Icons.Default.MyLocation, contentDescription = "Update location") }
            if (controller.hasCompass) {
                FilledTonalIconButton(onClick = { calibrating = true }) { Icon(Icons.Default.Explore, contentDescription = "Calibrate compass") }
            }
        }

        Surface(Modifier.align(Alignment.BottomCenter).padding(12.dp).fillMaxWidth(), color = Color(0xE614161B), shape = MaterialTheme.shapes.medium) {
            Column(Modifier.padding(horizontal = 14.dp, vertical = 10.dp)) {
                Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    FilterChip(selected = live, enabled = controller.hasCompass, onClick = { following = !following }, label = { Text("Follow phone") })
                    FilterChip(
                        selected = camera,
                        onClick = {
                            when {
                                camera -> camera = false
                                granted(Manifest.permission.CAMERA) -> camera = true
                                else -> askCamera.launch(Manifest.permission.CAMERA)
                            }
                        },
                        label = { Text("Camera") }
                    )
                    FilterChip(selected = showLines, onClick = { showLines = !showLines }, label = { Text("Constellations") })
                    FilterChip(selected = showDeepSky, onClick = { showDeepSky = !showDeepSky }, label = { Text("Nebulae and galaxies") })
                }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    val at = Instant.ofEpochMilli(time).atZone(ZoneId.systemDefault()).format(DateTimeFormatter.ofLocalizedTime(FormatStyle.SHORT))
                    Text(if (hoursAhead == 0f) "Now" else at, Modifier.width(76.dp), style = ReadoutStyle)
                    Slider(value = hoursAhead, onValueChange = { hoursAhead = if (abs(it) < 0.25f) 0f else it }, valueRange = -12f..12f, modifier = Modifier.weight(1f))
                }
            }
        }
    }

    if (calibrating) CalibrationDialog(sensors, nudge, { nudge = it }) { calibrating = false }
}

private fun compassPoint(az: Double) = listOf("N", "NE", "E", "SE", "S", "SW", "W", "NW")[((az + 22.5) / 45).toInt() % 8]

@Composable
private fun Plate(content: @Composable ColumnScope.() -> Unit) {
    Surface(color = Color(0xCC14161B), shape = MaterialTheme.shapes.small) { Column(Modifier.padding(horizontal = 12.dp, vertical = 8.dp), content = content) }
}

@Composable
private fun CameraView() {
    val owner = LocalLifecycleOwner.current
    val context = LocalContext.current
    AndroidView(
        modifier = Modifier.fillMaxSize(),
        factory = { ctx ->
            PreviewView(ctx).apply {
                implementationMode = PreviewView.ImplementationMode.COMPATIBLE // a TextureView, so red night vision applies to it too
                val future = ProcessCameraProvider.getInstance(ctx)
                future.addListener({
                    runCatching {
                        val preview = Preview.Builder().build().also { it.surfaceProvider = surfaceProvider }
                        future.get().unbindAll()
                        future.get().bindToLifecycle(owner, CameraSelector.DEFAULT_BACK_CAMERA, preview)
                    }
                }, ContextCompat.getMainExecutor(ctx))
            }
        }
    )
    DisposableEffect(Unit) {
        onDispose { ProcessCameraProvider.getInstance(context).let { f -> f.addListener({ runCatching { f.get().unbindAll() } }, ContextCompat.getMainExecutor(context)) } }
    }
}

@Composable
private fun SkyCanvas(
    scene: SkyScene, view: ViewBasis, camera: Boolean, fovDeg: Double,
    showLines: Boolean, showDeepSky: Boolean, targetId: String?, modifier: Modifier
) {
    val gold = MaterialTheme.colorScheme.primary
    val label = remember { Paint(Paint.ANTI_ALIAS_FLAG) }
    val path = remember { Path() }
    Canvas(modifier) {
        val cx = size.width / 2
        val cy = size.height / 2
        // Over the camera the map must match a lens (gnomonic), measured along the tall side of the sensor.
        // On its own, a stereographic map keeps constellations in shape out to wide angles.
        val focal = if (camera) max(size.width, size.height) / 2 / tan(Math.toRadians(fovDeg / 2)) else size.width / 4 / tan(Math.toRadians(fovDeg / 4))
        val edge = max(size.width, size.height) * 1.5f

        fun project(v: SkyVector): Offset? {
            val f = v.dot(view.forward)
            if (f < if (camera) 0.15 else -0.5) return null
            val k = focal * if (camera) 1 / f else 2 / (1 + f)
            val x = cx + (v.dot(view.right) * k).toFloat()
            val y = cy - (v.dot(view.up) * k).toFloat()
            return if (abs(x - cx) > edge || abs(y - cy) > edge) null else Offset(x, y)
        }
        val perDegree = (focal * if (camera) PI / 180 else PI / 180).toFloat()
        val canvas = drawContext.canvas.nativeCanvas
        fun write(s: String, at: Offset, colour: Color, sizeSp: Float, dx: Float = 0f, dy: Float = 0f, centred: Boolean = false) {
            label.textSize = sizeSp.sp.toPx()
            label.color = colour.toArgb()
            canvas.drawText(s, at.x + dx - if (centred) label.measureText(s) / 2 else 0f, at.y + dy, label)
        }

        // Milky Way: overlapping soft discs along the galactic equator, wider and brighter at the core
        for ((v, halfWidth, brightness) in scene.milkyWay) {
            val p = project(v) ?: continue
            val r = (halfWidth * perDegree * 1.5).toFloat()
            drawCircle(
                Brush.radialGradient(listOf(Color(0xFFD9C7A8).copy(alpha = 0.15f * brightness.toFloat()), Color.Transparent), center = p, radius = r),
                radius = r, center = p
            )
        }

        // Horizon, with everything below it dimmed when it is roughly level on screen
        path.reset()
        var started = false
        for (v in horizon) {
            val p = project(v)
            if (p == null) {
                started = false
                continue
            }
            if (started) path.lineTo(p.x, p.y) else path.moveTo(p.x, p.y)
            started = true
        }
        drawPath(path, Color(0xFF7FA48C), style = Stroke(1.5.dp.toPx()))
        for ((s, v) in cardinals) project(v)?.let { write(s, it, Color(0xFFB6D3C0), if (s.length == 1) 16f else 12f, dy = -8.dp.toPx(), centred = true) }

        if (showLines) {
            val named = mutableSetOf<String>()
            for ((name, a, b) in scene.lines) {
                val p = project(a) ?: continue
                val q = project(b) ?: continue
                drawLine(Color(0x809DB8C7), p, q, 1.dp.toPx())
                if (named.add(name)) write(name, (p + q) / 2f, Color(0x999DB8C7), 11f, dy = -6.dp.toPx())
            }
            for (v in scene.lineStars) project(v)?.let { drawCircle(Color(0xFFDDE6EC), 1.6.dp.toPx(), it) }
        }

        for ((o, v) in scene.objects) {
            if (!showDeepSky && o.type in deepSky) continue
            val p = project(v) ?: continue
            val colour = Color(o.colorHex).copy(alpha = if (v.z < 0) 0.35f else 1f)
            when (o.type) {
                SkyObjectType.STAR -> {
                    val r = (3.4f - o.magnitude.toFloat() * 0.8f).coerceIn(1.6f, 4.6f).dp.toPx()
                    drawCircle(colour, r, p)
                    if (o.magnitude < 1.3 || o.id == targetId) write(o.commonName, p, Color(0xCCECE8E1), 11f, dx = r + 5.dp.toPx(), dy = 4.dp.toPx())
                }
                SkyObjectType.PLANET, SkyObjectType.MOON, SkyObjectType.SUN -> {
                    drawCircle(colour, (if (o.type == SkyObjectType.PLANET) 4.5f else 9f).dp.toPx(), p)
                    write(o.commonName, p, colour, 12f, dx = 12.dp.toPx(), dy = 4.dp.toPx())
                }
                else -> {
                    drawCircle(colour, 7.dp.toPx(), p, style = Stroke(1.5.dp.toPx(), pathEffect = if (o.type == SkyObjectType.NEBULA) PathEffect.dashPathEffect(floatArrayOf(8f, 6f)) else null))
                    if (o.magnitude < 5 || o.id == targetId || fovDeg < 45) write(o.commonName, p, colour, 11f, dx = 11.dp.toPx(), dy = 4.dp.toPx())
                }
            }
        }

        // When the core is off screen, an arrow at the edge says which way to turn
        val seen = project(scene.core)
        if (seen == null || seen.x !in 0f..size.width || seen.y !in 0f..size.height) {
            val dx = scene.core.dot(view.right)
            val dy = -scene.core.dot(view.up)
            val len = hypot(dx, dy).coerceAtLeast(1e-6)
            val reach = min(size.width, size.height) * 0.36f
            val dir = Offset((dx / len).toFloat(), (dy / len).toFloat())
            val tip = Offset(cx, cy) + dir * reach
            val side = Offset(-dir.y, dir.x) * 7.dp.toPx()
            val back = tip - dir * 14.dp.toPx()
            path.reset()
            path.moveTo(tip.x, tip.y)
            path.lineTo(back.x + side.x, back.y + side.y)
            path.lineTo(back.x - side.x, back.y - side.y)
            path.close()
            drawPath(path, gold)
            write("Milky Way core", back - dir * 14.dp.toPx(), gold, 11f, centred = true)
        }

        drawCircle(Color(0x99ECE8E1), 16.dp.toPx(), Offset(cx, cy), style = Stroke(1.dp.toPx()))
    }
}

@Composable
private fun CalibrationDialog(sensors: SkySensorState, nudge: Float, onNudge: (Float) -> Unit, onDismiss: () -> Unit) {
    val turn = rememberInfiniteTransition(label = "figure eight")
    val phase by turn.animateFloat(0f, (2 * PI).toFloat(), infiniteRepeatable(tween(2600, easing = LinearEasing)), label = "phase")
    val (accuracy, good) = when (sensors.compassAccuracy) {
        SensorManager.SENSOR_STATUS_ACCURACY_HIGH -> "Good" to true
        SensorManager.SENSOR_STATUS_ACCURACY_MEDIUM -> "Fair" to true
        else -> "Poor" to false
    }
    val mark = MaterialTheme.colorScheme.primary
    val track = MaterialTheme.colorScheme.outline
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Calibrate the compass") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text("Hold the phone away from the tripod and anything steel, and move it slowly in a figure eight until the accuracy is good.")
                Canvas(Modifier.fillMaxWidth().height(80.dp)) {
                    fun at(t: Float) = Offset(size.width * (0.5f + 0.34f * sin(t)), size.height * (0.5f + 0.32f * sin(2 * t)))
                    for (i in 0..60) drawCircle(track, 1.dp.toPx(), at(i / 60f * 2 * PI.toFloat()))
                    drawCircle(mark, 5.dp.toPx(), at(phase))
                }
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("Accuracy")
                    Text(accuracy, fontWeight = FontWeight.SemiBold, color = if (good) MaterialTheme.colorScheme.tertiary else MaterialTheme.colorScheme.error)
                }
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("Magnetic field")
                    Text("${sensors.magneticFieldMicroTesla.toInt()} µT, normal is 25 to 65", style = MaterialTheme.typography.bodySmall)
                }
                Text("Still a little off? Turn the map by ${nudge.roundToInt()}° to match a star you know.", style = MaterialTheme.typography.bodySmall)
                Slider(value = nudge, onValueChange = onNudge, valueRange = -30f..30f)
            }
        },
        confirmButton = { TextButton(onClick = onDismiss) { Text("Done") } },
        dismissButton = { TextButton(onClick = { onNudge(0f) }) { Text("Reset turn") } }
    )
}
