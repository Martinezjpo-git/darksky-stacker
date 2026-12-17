package com.darksky.stacker.ui.screens

import android.Manifest
import android.content.pm.PackageManager
import android.hardware.SensorManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.core.CameraSelector
import androidx.camera.core.Preview
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.compose.animation.core.*
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import com.darksky.stacker.skymap.*
import kotlinx.coroutines.delay
import kotlin.math.*

@Composable
fun SkyMapScreen() {
    val context = LocalContext.current
    val lifecycleOwner = LocalLifecycleOwner.current

    val sensorController = remember { SkySensorController(context) }
    val sensorState by sensorController.state.collectAsState()

    var arCameraEnabled by remember { mutableStateOf(false) }
    var sensorTracking by remember { mutableStateOf(true) }
    var manualAz by remember { mutableStateOf(180.0) }
    var manualAlt by remember { mutableStateOf(35.0) }
    var azimuthOffsetDeg by remember { mutableStateOf(0.0f) }
    var fovDeg by remember { mutableStateOf(62.0f) }
    var showCalibrationDialog by remember { mutableStateOf(false) }
    var showConstellations by remember { mutableStateOf(true) }
    var showDeepSky by remember { mutableStateOf(true) }
    var showPlanets by remember { mutableStateOf(true) }
    var nowMillis by remember { mutableStateOf(System.currentTimeMillis()) }

    var hasCameraPerm by remember {
        mutableStateOf(ContextCompat.checkSelfPermission(context, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED)
    }
    var hasLocPerm by remember {
        mutableStateOf(ContextCompat.checkSelfPermission(context, Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED)
    }

    val permLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { res ->
        hasCameraPerm = res[Manifest.permission.CAMERA] == true || hasCameraPerm
        hasLocPerm = res[Manifest.permission.ACCESS_FINE_LOCATION] == true || hasLocPerm
        if (hasLocPerm) sensorController.refreshLocation()
    }

    DisposableEffect(Unit) {
        sensorController.start()
        onDispose { sensorController.stop() }
    }

    // Update sky clock every 5 seconds
    LaunchedEffect(Unit) {
        while (true) {
            nowMillis = System.currentTimeMillis()
            delay(5000L)
        }
    }

    val viewAz = ((if (sensorTracking) sensorState.azimuthDeg else manualAz) + azimuthOffsetDeg + 360.0) % 360.0
    val viewAlt = (if (sensorTracking) sensorState.altitudeDeg else manualAlt).coerceIn(-85.0, 85.0)

    val allObjects = remember(nowMillis) {
        AstronomyEngine.catalogObjects + AstronomyEngine.computeSolarSystemObjects(nowMillis)
    }

    // Project objects to Horizontal coords and find nearest object to center reticle
    val projected = remember(allObjects, nowMillis, sensorState.latitudeDeg, sensorState.longitudeDeg) {
        allObjects.map { obj ->
            obj to AstronomyEngine.equatorialToHorizontal(
                obj.raHours, obj.decDeg, sensorState.latitudeDeg, sensorState.longitudeDeg, nowMillis
            )
        }
    }

    val targetObject = remember(projected, viewAz, viewAlt, showDeepSky, showPlanets) {
        projected
            .filter { (o, _) ->
                when (o.type) {
                    SkyObjectType.GALAXY, SkyObjectType.NEBULA, SkyObjectType.CLUSTER -> showDeepSky
                    SkyObjectType.PLANET, SkyObjectType.MOON, SkyObjectType.SUN -> showPlanets
                    SkyObjectType.STAR -> true
                }
            }
            .minByOrNull { (_, hc) -> AstronomyEngine.angularSeparationDeg(viewAz, viewAlt, hc.azimuthDeg, hc.altitudeDeg) }
            ?.takeIf { (_, hc) -> AstronomyEngine.angularSeparationDeg(viewAz, viewAlt, hc.azimuthDeg, hc.altitudeDeg) < 12.0 }
    }

    Box(modifier = Modifier.fillMaxSize().background(Color(0xFF040711))) {
        // Optional CameraX AR Live View behind the sky map
        if (arCameraEnabled && hasCameraPerm) {
            AndroidView(
                modifier = Modifier.fillMaxSize(),
                factory = { ctx ->
                    val pv = PreviewView(ctx)
                    val cameraProviderFuture = ProcessCameraProvider.getInstance(ctx)
                    cameraProviderFuture.addListener({
                        val provider = cameraProviderFuture.get()
                        val preview = Preview.Builder().build().also { it.surfaceProvider = pv.surfaceProvider }
                        runCatching {
                            provider.unbindAll()
                            provider.bindToLifecycle(lifecycleOwner, CameraSelector.DEFAULT_BACK_CAMERA, preview)
                        }
                    }, ContextCompat.getMainExecutor(ctx))
                    pv
                }
            )
            // Subtle dark scrim so faint star labels remain legible over camera feed
            Box(Modifier.fillMaxSize().background(Color(0x55000000)))
        }

        // Stellarium-style Sky Canvas
        Canvas(
            modifier = Modifier
                .fillMaxSize()
                .pointerInput(Unit) {
                    detectDragGestures { change, dragAmount ->
                        change.consume()
                        sensorTracking = false
                        manualAz = (manualAz - dragAmount.x * 0.12 + 360.0) % 360.0
                        manualAlt = (manualAlt + dragAmount.y * 0.12).coerceIn(-85.0, 85.0)
                    }
                }
        ) {
            val cx = size.width * 0.5f
            val cy = size.height * 0.5f
            val pxPerDeg = size.width / fovDeg

            fun projectToScreen(az: Double, alt: Double): Offset? {
                var dAz = ((az - viewAz + 540.0) % 360.0) - 180.0
                val cosAlt = cos(Math.toRadians(alt)).coerceAtLeast(0.15)
                val xDeg = dAz * cosAlt
                val yDeg = alt - viewAlt
                if (abs(xDeg) > fovDeg * 0.85 || abs(yDeg) > fovDeg * 1.1) return null
                return Offset((cx + xDeg * pxPerDeg).toFloat(), (cy - yDeg * pxPerDeg).toFloat())
            }

            // Horizon line & cardinal labels
            val horizonY = (cy + viewAlt * pxPerDeg).toFloat()
            if (horizonY in -50f..(size.height + 50f)) {
                drawLine(
                    color = Color(0x8834D399),
                    start = Offset(0f, horizonY),
                    end = Offset(size.width, horizonY),
                    strokeWidth = 2f,
                    pathEffect = PathEffect.dashPathEffect(floatArrayOf(12f, 8f))
                )
                val cardinals = listOf(0.0 to "N", 45.0 to "NE", 90.0 to "E", 135.0 to "SE", 180.0 to "S", 225.0 to "SW", 270.0 to "W", 315.0 to "NW")
                val cardPaint = android.graphics.Paint().apply {
                    color = android.graphics.Color.parseColor("#34D399")
                    textSize = 34f
                    isAntiAlias = true
                    textAlign = android.graphics.Paint.Align.CENTER
                }
                for ((az, lbl) in cardinals) {
                    projectToScreen(az, 0.0)?.let { pos ->
                        drawContext.canvas.nativeCanvas.drawText(lbl, pos.x, horizonY - 12f, cardPaint)
                    }
                }
            }

            // Constellation stick figures
            if (showConstellations) {
                val labelDrawn = mutableSetOf<String>()
                val constPaint = android.graphics.Paint().apply {
                    color = android.graphics.Color.parseColor("#7793C5FD")
                    textSize = 28f
                    isAntiAlias = true
                }
                for (line in AstronomyEngine.constellationLines) {
                    val h1 = AstronomyEngine.equatorialToHorizontal(line.ra1, line.dec1, sensorState.latitudeDeg, sensorState.longitudeDeg, nowMillis)
                    val h2 = AstronomyEngine.equatorialToHorizontal(line.ra2, line.dec2, sensorState.latitudeDeg, sensorState.longitudeDeg, nowMillis)
                    val p1 = projectToScreen(h1.azimuthDeg, h1.altitudeDeg)
                    val p2 = projectToScreen(h2.azimuthDeg, h2.altitudeDeg)
                    if (p1 != null && p2 != null) {
                        drawLine(Color(0x6660A5FA), p1, p2, strokeWidth = 2f)
                        if (labelDrawn.add(line.name)) {
                            drawContext.canvas.nativeCanvas.drawText(line.name, (p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f - 10f, constPaint)
                        }
                    }
                }
            }

            // Stars, Deep-Sky Objects & Planets
            val textPaint = android.graphics.Paint().apply {
                textSize = 27f
                isAntiAlias = true
            }
            for ((obj, hc) in projected) {
                if (obj.type in setOf(SkyObjectType.GALAXY, SkyObjectType.NEBULA, SkyObjectType.CLUSTER) && !showDeepSky) continue
                if (obj.type in setOf(SkyObjectType.PLANET, SkyObjectType.MOON, SkyObjectType.SUN) && !showPlanets) continue
                val pos = projectToScreen(hc.azimuthDeg, hc.altitudeDeg) ?: continue
                val col = Color(obj.colorHex)

                when (obj.type) {
                    SkyObjectType.STAR -> {
                        val r = (7.5f - obj.magnitude.toFloat() * 1.8f).coerceIn(2.5f, 9f)
                        drawCircle(col, radius = r, center = pos)
                        if (obj.magnitude < 1.3) {
                            textPaint.color = android.graphics.Color.parseColor("#CCFFFFFF")
                            drawContext.canvas.nativeCanvas.drawText(obj.commonName, pos.x + r + 6f, pos.y + 8f, textPaint)
                        }
                    }
                    SkyObjectType.GALAXY -> {
                        drawCircle(col, radius = 15f, center = pos, style = Stroke(width = 2.5f))
                        textPaint.color = android.graphics.Color.parseColor("#93C5FD")
                        drawContext.canvas.nativeCanvas.drawText(obj.commonName, pos.x + 18f, pos.y + 8f, textPaint)
                    }
                    SkyObjectType.NEBULA -> {
                        drawCircle(
                            col, radius = 16f, center = pos,
                            style = Stroke(width = 2.5f, pathEffect = PathEffect.dashPathEffect(floatArrayOf(8f, 6f)))
                        )
                        textPaint.color = android.graphics.Color.parseColor("#F472B6")
                        drawContext.canvas.nativeCanvas.drawText(obj.commonName, pos.x + 20f, pos.y + 8f, textPaint)
                    }
                    SkyObjectType.CLUSTER -> {
                        drawCircle(
                            col, radius = 13f, center = pos,
                            style = Stroke(width = 2f, pathEffect = PathEffect.dashPathEffect(floatArrayOf(4f, 6f)))
                        )
                        textPaint.color = android.graphics.Color.parseColor("#FCD34D")
                        drawContext.canvas.nativeCanvas.drawText(obj.commonName, pos.x + 16f, pos.y + 8f, textPaint)
                    }
                    SkyObjectType.PLANET, SkyObjectType.MOON, SkyObjectType.SUN -> {
                        drawCircle(col, radius = 10f, center = pos)
                        drawCircle(col.copy(alpha = 0.35f), radius = 18f, center = pos, style = Stroke(2f))
                        textPaint.color = android.graphics.Color.parseColor("#FEF08A")
                        drawContext.canvas.nativeCanvas.drawText(obj.commonName, pos.x + 20f, pos.y + 8f, textPaint)
                    }
                }
            }

            // Center Target Reticle
            drawCircle(Color(0xAAFFFFFF), radius = 26f, center = Offset(cx, cy), style = Stroke(2f))
            drawLine(Color(0xAAFFFFFF), Offset(cx - 38f, cy), Offset(cx - 14f, cy), 2f)
            drawLine(Color(0xAAFFFFFF), Offset(cx + 14f, cy), Offset(cx + 38f, cy), 2f)
            drawLine(Color(0xAAFFFFFF), Offset(cx, cy - 38f), Offset(cx, cy - 14f), 2f)
            drawLine(Color(0xAAFFFFFF), Offset(cx, cy + 14f), Offset(cx, cy + 38f), 2f)
        }

        // Top HUD: Pointing Info + Compass Calibration Warning
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .align(Alignment.TopCenter)
                .padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Surface(color = Color(0xCC0D1324), shape = RoundedCornerShape(12.dp)) {
                    Column(Modifier.padding(horizontal = 12.dp, vertical = 8.dp)) {
                        Text(
                            text = "AZ ${viewAz.toInt()}°  •  ALT ${viewAlt.toInt()}°",
                            fontWeight = FontWeight.Bold,
                            fontSize = 13.sp,
                            color = MaterialTheme.colorScheme.primary
                        )
                        Text(
                            text = if (sensorState.hasGpsFix) "GPS Locked (${String.format("%.2f, %.2f", sensorState.latitudeDeg, sensorState.longitudeDeg)})"
                            else "Using default sky location (tap GPS)",
                            fontSize = 11.sp,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }

                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    FilledTonalIconButton(onClick = {
                        if (!hasLocPerm) {
                            permLauncher.launch(arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.CAMERA))
                        } else {
                            sensorController.refreshLocation()
                        }
                    }) {
                        Icon(Icons.Default.MyLocation, contentDescription = "Refresh GPS")
                    }
                    FilledTonalIconButton(
                        onClick = { showCalibrationDialog = true },
                        colors = IconButtonDefaults.filledTonalIconButtonColors(
                            containerColor = if (sensorState.needsCalibration) Color(0xFF7F1D1D) else MaterialTheme.colorScheme.surfaceVariant
                        )
                    ) {
                        Icon(Icons.Default.Explore, contentDescription = "Calibrate Compass")
                    }
                }
            }

            if (sensorState.needsCalibration) {
                Surface(
                    onClick = { showCalibrationDialog = true },
                    color = Color(0xDD7C2D12),
                    shape = RoundedCornerShape(10.dp)
                ) {
                    Row(
                        Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Text(
                            "Compass accuracy low (${sensorState.magneticFieldMicroTesla.toInt()} µT) — Tap to calibrate",
                            fontSize = 12.sp,
                            color = Color.White
                        )
                        Icon(Icons.Default.Warning, contentDescription = null, tint = Color(0xFFFDE047), modifier = Modifier.size(18.dp))
                    }
                }
            }

            // Selected object under reticle
            targetObject?.let { (obj, hc) ->
                Surface(color = Color(0xDD0D1324), shape = RoundedCornerShape(12.dp)) {
                    Row(
                        Modifier.fillMaxWidth().padding(12.dp),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column {
                            Text("${obj.commonName} (${obj.name})", fontWeight = FontWeight.Bold, fontSize = 15.sp)
                            Text(
                                "${obj.type.label} • Mag ${String.format("%.1f", obj.magnitude)} • Alt ${hc.altitudeDeg.toInt()}° / Az ${hc.azimuthDeg.toInt()}°",
                                fontSize = 12.sp,
                                color = MaterialTheme.colorScheme.onSurfaceVariant
                            )
                        }
                        Badge { Text(obj.type.label) }
                    }
                }
            }
        }

        // Bottom Controls: AR Camera Toggle, Sensor Lock, Layer Chips, FOV Zoom
        Surface(
            modifier = Modifier
                .fillMaxWidth()
                .align(Alignment.BottomCenter)
                .padding(12.dp),
            color = Color(0xDD0D1324),
            shape = RoundedCornerShape(16.dp)
        ) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Row(
                    Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    FilterChip(
                        selected = arCameraEnabled,
                        onClick = {
                            if (!hasCameraPerm) {
                                permLauncher.launch(arrayOf(Manifest.permission.CAMERA, Manifest.permission.ACCESS_FINE_LOCATION))
                            }
                            arCameraEnabled = !arCameraEnabled
                        },
                        label = { Text("AR Cam", fontSize = 12.sp) }
                    )
                    FilterChip(
                        selected = sensorTracking,
                        onClick = { sensorTracking = !sensorTracking },
                        label = { Text(if (sensorTracking) "Live" else "Manual", fontSize = 12.sp) }
                    )
                    FilterChip(
                        selected = showDeepSky,
                        onClick = { showDeepSky = !showDeepSky },
                        label = { Text("Neb/Gal", fontSize = 12.sp) }
                    )
                    FilterChip(
                        selected = showConstellations,
                        onClick = { showConstellations = !showConstellations },
                        label = { Text("Lines", fontSize = 12.sp) }
                    )
                }

                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("FOV ${fovDeg.toInt()}°", fontSize = 11.sp, modifier = Modifier.width(56.dp))
                    Slider(
                        value = fovDeg,
                        onValueChange = { fovDeg = it },
                        valueRange = 25f..100f,
                        modifier = Modifier.weight(1f)
                    )
                }
            }
        }
    }

    if (showCalibrationDialog) {
        CompassCalibrationDialog(
            sensorState = sensorState,
            azimuthOffsetDeg = azimuthOffsetDeg,
            onAzimuthOffsetChange = { azimuthOffsetDeg = it },
            onDismiss = { showCalibrationDialog = false }
        )
    }
}

@Composable
private fun CompassCalibrationDialog(
    sensorState: SkySensorState,
    azimuthOffsetDeg: Float,
    onAzimuthOffsetChange: (Float) -> Unit,
    onDismiss: () -> Unit
) {
    val infinite = rememberInfiniteTransition(label = "fig8")
    val phase by infinite.animateFloat(
        initialValue = 0f,
        targetValue = (2f * PI).toFloat(),
        animationSpec = infiniteRepeatable(tween(2400, easing = LinearEasing)),
        label = "phase"
    )

    val accLabel = when (sensorState.compassAccuracy) {
        SensorManager.SENSOR_STATUS_ACCURACY_HIGH -> "High (Calibrated)"
        SensorManager.SENSOR_STATUS_ACCURACY_MEDIUM -> "Medium"
        SensorManager.SENSOR_STATUS_ACCURACY_LOW -> "Low — Move in Figure-8"
        else -> "Unreliable — Move in Figure-8"
    }
    val accColor = when (sensorState.compassAccuracy) {
        SensorManager.SENSOR_STATUS_ACCURACY_HIGH -> Color(0xFF34D399)
        SensorManager.SENSOR_STATUS_ACCURACY_MEDIUM -> Color(0xFFFBBF24)
        else -> Color(0xFFF87171)
    }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Compass Calibration") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text(
                    "Wave your phone slowly in a Figure-8 motion away from metal tripods or magnets until accuracy reaches High.",
                    fontSize = 13.sp
                )

                // Animated Figure-8 guide
                Canvas(modifier = Modifier.fillMaxWidth().height(90.dp)) {
                    val cx = size.width / 2f
                    val cy = size.height / 2f
                    val rx = size.width * 0.34f
                    val ry = size.height * 0.34f
                    // Draw figure-8 path dots
                    for (i in 0..60) {
                        val t = (i / 60f) * 2f * PI.toFloat()
                        val x = cx + rx * sin(t)
                        val y = cy + ry * sin(2f * t) * 0.85f
                        drawCircle(Color(0x4460A5FA), radius = 3f, center = Offset(x, y))
                    }
                    // Moving indicator
                    val px = cx + rx * sin(phase)
                    val py = cy + ry * sin(2f * phase) * 0.85f
                    drawCircle(Color(0xFF60A5FA), radius = 10f, center = Offset(px, py))
                }

                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("Accuracy:", fontSize = 13.sp)
                    Text(accLabel, fontSize = 13.sp, fontWeight = FontWeight.Bold, color = accColor)
                }
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text("Magnetic Field:", fontSize = 13.sp)
                    Text("${sensorState.magneticFieldMicroTesla.toInt()} µT (Earth normal: 25–65 µT)", fontSize = 12.sp)
                }

                HorizontalDivider()
                Text("Manual Azimuth Nudge: ${azimuthOffsetDeg.toInt()}°", fontSize = 12.sp)
                Slider(
                    value = azimuthOffsetDeg,
                    onValueChange = onAzimuthOffsetChange,
                    valueRange = -45f..45f
                )
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) { Text("Done") }
        },
        dismissButton = {
            TextButton(onClick = { onAzimuthOffsetChange(0f) }) { Text("Reset Nudge") }
        }
    )
}
