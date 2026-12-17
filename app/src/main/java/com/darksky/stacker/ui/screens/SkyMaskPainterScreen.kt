package com.darksky.stacker.ui.screens

import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.nativeengine.NativeStackerEngine
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlin.math.hypot

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun SkyMaskPainterScreen(
    project: StackProject,
    existingMask: Triple<FloatArray, Int, Int>?,
    onSaveMask: (FloatArray, Int, Int) -> Unit,
    onBack: () -> Unit
) {
    val context = LocalContext.current
    val gridW = 128
    val gridH = 96

    var previewBitmap by remember { mutableStateOf<Bitmap?>(null) }
    var loading by remember { mutableStateOf(true) }
    var paintSky by remember { mutableStateOf(true) }
    var brushRadiusCells by remember { mutableStateOf(8f) }
    var canvasSize by remember { mutableStateOf(IntSize(1, 1)) }

    // 1.0 = Sky (aligned on stars), 0.0 = Ground (frozen sharp)
    val mask = remember {
        val arr = if (existingMask != null && existingMask.second == gridW && existingMask.third == gridH) {
            existingMask.first.copyOf()
        } else {
            // Default: top 60% sky, bottom 40% ground
            FloatArray(gridW * gridH) { idx -> if ((idx / gridW) < (gridH * 0.60f)) 1f else 0f }
        }
        mutableStateOf(arr)
    }
    var paintTick by remember { mutableIntStateOf(0) }

    LaunchedEffect(project.id) {
        loading = true
        val ref = project.lightFrames.getOrNull(project.referenceIndex) ?: project.lightFrames.firstOrNull()
        if (ref != null) {
            previewBitmap = withContext(Dispatchers.IO) {
                NativeStackerEngine.decodePreviewBitmap(context, Uri.parse(ref.uriString), ref.displayName, 960)
            }
        }
        loading = false
    }

    fun paintAt(pos: Offset) {
        if (canvasSize.width <= 0 || canvasSize.height <= 0) return
        val cx = (pos.x / canvasSize.width) * gridW
        val cy = (pos.y / canvasSize.height) * gridH
        val r = brushRadiusCells
        val valToSet = if (paintSky) 1f else 0f
        val arr = mask.value
        val x0 = (cx - r).toInt().coerceIn(0, gridW - 1)
        val x1 = (cx + r).toInt().coerceIn(0, gridW - 1)
        val y0 = (cy - r).toInt().coerceIn(0, gridH - 1)
        val y1 = (cy + r).toInt().coerceIn(0, gridH - 1)
        for (y in y0..y1) {
            for (x in x0..x1) {
                if (hypot(x - cx, y - cy) <= r) {
                    arr[y * gridW + x] = valToSet
                }
            }
        }
        paintTick++
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Paint Sky Mask") },
                navigationIcon = {
                    IconButton(onClick = onBack) { Icon(Icons.Default.ArrowBack, contentDescription = "Back") }
                },
                actions = {
                    TextButton(onClick = { onSaveMask(mask.value, gridW, gridH) }) {
                        Text("Save Mask")
                    }
                }
            )
        }
    ) { padding ->
        Column(
            modifier = Modifier.fillMaxSize().padding(padding),
            verticalArrangement = Arrangement.SpaceBetween
        ) {
            Text(
                "Paint over the SKY in cyan (use S Pen or finger). Unpainted areas stay frozen sharp as the foreground.",
                fontSize = 12.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 6.dp)
            )

            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .background(Color.Black)
                    .onSizeChanged { canvasSize = it },
                contentAlignment = Alignment.Center
            ) {
                if (loading) {
                    CircularProgressIndicator()
                } else {
                    previewBitmap?.let { bmp ->
                        Image(
                            bitmap = bmp.asImageBitmap(),
                            contentDescription = "Base frame preview",
                            contentScale = ContentScale.FillBounds,
                            modifier = Modifier.fillMaxSize()
                        )
                    }
                    // Interactive Sky Mask Overlay
                    Canvas(
                        modifier = Modifier
                            .fillMaxSize()
                            .pointerInput(paintSky, brushRadiusCells) {
                                detectTapGestures { offset -> paintAt(offset) }
                            }
                            .pointerInput(paintSky, brushRadiusCells) {
                                detectDragGestures { change, _ ->
                                    change.consume()
                                    paintAt(change.position)
                                }
                            }
                    ) {
                        val tick = paintTick // trigger recomposition on stroke
                        if (tick >= 0) {
                            val cellW = size.width / gridW
                            val cellH = size.height / gridH
                            val arr = mask.value
                            val skyOverlay = Color(0x6638BDF8)
                            for (y in 0 until gridH) {
                                val row = y * gridW
                                for (x in 0 until gridW) {
                                    if (arr[row + x] > 0.5f) {
                                        drawRect(
                                            color = skyOverlay,
                                            topLeft = Offset(x * cellW, y * cellH),
                                            size = Size(cellW + 0.5f, cellH + 0.5f)
                                        )
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Surface(tonalElevation = 3.dp) {
                Column(Modifier.fillMaxWidth().padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        FilterChip(
                            selected = paintSky,
                            onClick = { paintSky = true },
                            label = { Text("Paint Sky") },
                            leadingIcon = { Icon(Icons.Default.Brush, contentDescription = null, modifier = Modifier.size(16.dp)) },
                            modifier = Modifier.weight(1f)
                        )
                        FilterChip(
                            selected = !paintSky,
                            onClick = { paintSky = false },
                            label = { Text("Erase (Ground)") },
                            leadingIcon = { Icon(Icons.Default.AutoFixOff, contentDescription = null, modifier = Modifier.size(16.dp)) },
                            modifier = Modifier.weight(1f)
                        )
                    }

                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text("Brush", fontSize = 12.sp, modifier = Modifier.width(48.dp))
                        Slider(
                            value = brushRadiusCells,
                            onValueChange = { brushRadiusCells = it },
                            valueRange = 2f..22f,
                            modifier = Modifier.weight(1f)
                        )
                    }

                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(
                            onClick = {
                                val arr = mask.value
                                for (y in 0 until gridH) {
                                    for (x in 0 until gridW) arr[y * gridW + x] = if (y < gridH * 0.6f) 1f else 0f
                                }
                                paintTick++
                            },
                            modifier = Modifier.weight(1f)
                        ) { Text("Top 60%", fontSize = 12.sp) }

                        OutlinedButton(
                            onClick = {
                                mask.value.fill(1f)
                                paintTick++
                            },
                            modifier = Modifier.weight(1f)
                        ) { Text("All Sky", fontSize = 12.sp) }

                        OutlinedButton(
                            onClick = {
                                mask.value.fill(0f)
                                paintTick++
                            },
                            modifier = Modifier.weight(1f)
                        ) { Text("Clear", fontSize = 12.sp) }
                    }
                }
            }
        }
    }
}
