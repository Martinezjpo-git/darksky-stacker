package com.darksky.stacker.ui.screens

import android.content.ContentValues
import android.graphics.Bitmap
import android.os.Environment
import android.provider.MediaStore
import android.widget.Toast
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.nativeengine.NativeStackerEngine
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun DarkSkyEditorScreen(
    project: StackProject,
    repo: ProjectRepository,
    onSaveParams: (AstroEditParams) -> Unit,
    onBack: () -> Unit
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val workDir = remember(project.id) { repo.getWorkDir(project.id).absolutePath }

    var params by remember { mutableStateOf(project.editParams) }
    var autoBase by remember { mutableStateOf(project.autoEditParams ?: project.editParams) }
    var previewBitmap by remember { mutableStateOf<Bitmap?>(null) }
    var rawPreviewBitmap by remember { mutableStateOf<Bitmap?>(null) }
    var histogram by remember { mutableStateOf(IntArray(1024)) }
    var showBefore by remember { mutableStateOf(false) }
    var selectedTab by remember { mutableIntStateOf(0) }
    var isRendering by remember { mutableStateOf(false) }
    var isExporting by remember { mutableStateOf(false) }

    // Load linear stack into native editor session once
    LaunchedEffect(project.id) {
        isRendering = true
        val computedAuto = withContext(Dispatchers.IO) {
            NativeStackerEngine.loadEditorProject(workDir, 1100)
        }
        if (computedAuto != null) {
            autoBase = computedAuto
            if (project.autoEditParams == null) {
                params = computedAuto
            }
            // Render unedited baseline for Before/After toggle
            val unedited = AstroEditParams(
                exposure = 0f, blackPoint = 0f, asinhStretch = 0f, lightPollution = 0f,
                nebulaHazeBoost = 0f, deconvStrength = 0f, starReduction = 0f,
                autoNeutralizeBg = false, saturation = 1f, scnrGreen = 0f, chromaDenoise = 0f, lumaDenoise = 0f
            )
            rawPreviewBitmap = withContext(Dispatchers.IO) {
                NativeStackerEngine.renderEditorPreview(unedited)?.bitmap
            }
        }
        isRendering = false
    }

    // Debounced live re-render whenever any dial moves
    LaunchedEffect(params) {
        delay(60L)
        isRendering = true
        val rendered = withContext(Dispatchers.IO) {
            NativeStackerEngine.renderEditorPreview(params)
        }
        if (rendered != null) {
            previewBitmap = rendered.bitmap
            histogram = rendered.histogram1024
        }
        onSaveParams(params)
        isRendering = false
    }

    fun exportToGallery(asTiff16: Boolean) {
        scope.launch {
            isExporting = true
            val ok = withContext(Dispatchers.IO) {
                val safeName = project.name.replace(Regex("[^a-zA-Z0-9_-]"), "_")
                if (asTiff16) {
                    val tmpFile = File(context.cacheDir, "${safeName}_16bit.tiff")
                    if (!NativeStackerEngine.exportFullResTiff(workDir, params, tmpFile.absolutePath)) return@withContext false
                    val values = ContentValues().apply {
                        put(MediaStore.Images.Media.DISPLAY_NAME, "${safeName}_16bit.tiff")
                        put(MediaStore.Images.Media.MIME_TYPE, "image/tiff")
                        put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/DarkSkyStacker")
                    }
                    val uri = context.contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values) ?: return@withContext false
                    context.contentResolver.openOutputStream(uri)?.use { out ->
                        tmpFile.inputStream().use { it.copyTo(out) }
                    }
                    tmpFile.delete()
                    true
                } else {
                    val bmp = previewBitmap ?: return@withContext false
                    val values = ContentValues().apply {
                        put(MediaStore.Images.Media.DISPLAY_NAME, "${safeName}.jpg")
                        put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg")
                        put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/DarkSkyStacker")
                    }
                    val uri = context.contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values) ?: return@withContext false
                    context.contentResolver.openOutputStream(uri)?.use { out ->
                        bmp.compress(Bitmap.CompressFormat.JPEG, 96, out)
                    }
                    true
                }
            }
            isExporting = false
            Toast.makeText(
                context,
                if (ok) "Saved to Pictures/DarkSkyStacker!" else "Export failed",
                Toast.LENGTH_LONG
            ).show()
        }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Dark Sky Studio") },
                navigationIcon = {
                    IconButton(onClick = onBack) { Icon(Icons.Default.ArrowBack, contentDescription = "Back") }
                },
                actions = {
                    TextButton(onClick = { showBefore = !showBefore }) {
                        Text(if (showBefore) "Viewing Raw" else "Compare")
                    }
                    IconButton(onClick = { exportToGallery(asTiff16 = false) }, enabled = !isExporting) {
                        Icon(Icons.Default.SaveAlt, contentDescription = "Export JPEG")
                    }
                }
            )
        }
    ) { padding ->
        Column(
            modifier = Modifier.fillMaxSize().padding(padding)
        ) {
            // Image Preview + Live RGB Histogram
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(260.dp)
                    .background(Color.Black),
                contentAlignment = Alignment.Center
            ) {
                val bmp = if (showBefore) rawPreviewBitmap else previewBitmap
                if (bmp != null) {
                    Image(
                        bitmap = bmp.asImageBitmap(),
                        contentDescription = "Stacked astro photo",
                        contentScale = ContentScale.Fit,
                        modifier = Modifier.fillMaxSize()
                    )
                } else {
                    Text("No stacked output loaded", color = Color.Gray)
                }

                // Mini RGB Histogram in top-right corner
                Canvas(
                    modifier = Modifier
                        .align(Alignment.TopEnd)
                        .padding(8.dp)
                        .size(110.dp, 46.dp)
                        .background(Color(0x99000000))
                ) {
                    val maxVal = (0 until 256).maxOfOrNull { maxOf(histogram[it], histogram[256 + it], histogram[512 + it]) }
                        ?.coerceAtLeast(1) ?: 1
                    val dx = size.width / 256f
                    for (i in 0 until 256 step 2) {
                        val rH = (histogram[i].toFloat() / maxVal) * size.height
                        val gH = (histogram[256 + i].toFloat() / maxVal) * size.height
                        val bH = (histogram[512 + i].toFloat() / maxVal) * size.height
                        val x = i * dx
                        drawLine(Color(0x88EF4444), Offset(x, size.height), Offset(x, size.height - rH), strokeWidth = 1.5f)
                        drawLine(Color(0x8822C55E), Offset(x, size.height), Offset(x, size.height - gH), strokeWidth = 1.5f)
                        drawLine(Color(0x883B82F6), Offset(x, size.height), Offset(x, size.height - bH), strokeWidth = 1.5f)
                    }
                }

                if (isRendering || isExporting) {
                    CircularProgressIndicator(modifier = Modifier.align(Alignment.BottomEnd).padding(10.dp).size(22.dp), strokeWidth = 2.dp)
                }
            }

            // One-tap Astro Presets + Export 16-bit TIFF
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState())
                    .padding(horizontal = 12.dp, vertical = 6.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                AssistChip(onClick = { params = autoBase }, label = { Text("Auto") })
                AssistChip(onClick = { params = AstroEditParams.deepNebulaPreset(autoBase) }, label = { Text("Deep Nebula") })
                AssistChip(onClick = { params = AstroEditParams.milkyWayCrispPreset(autoBase) }, label = { Text("Milky Way") })
                AssistChip(onClick = { params = AstroEditParams.naturalDarkSkyPreset(autoBase) }, label = { Text("Natural") })
                AssistChip(
                    onClick = { exportToGallery(asTiff16 = true) },
                    enabled = !isExporting,
                    label = { Text("Export 16-bit TIFF") },
                    leadingIcon = { Icon(Icons.Default.HighQuality, contentDescription = null, modifier = Modifier.size(16.dp)) }
                )
            }

            // 3-Tab Astro Editing Suite
            TabRow(selectedTabIndex = selectedTab) {
                Tab(selected = selectedTab == 0, onClick = { selectedTab = 0 }, text = { Text("Stretch & Tone", fontSize = 12.sp) })
                Tab(selected = selectedTab == 1, onClick = { selectedTab = 1 }, text = { Text("Stars & Nebulae", fontSize = 12.sp) })
                Tab(selected = selectedTab == 2, onClick = { selectedTab = 2 }, text = { Text("Color & Noise", fontSize = 12.sp) })
            }

            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .verticalScroll(rememberScrollState())
                    .padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                when (selectedTab) {
                    0 -> {
                        DialRow("Nebula Asinh Stretch", params.asinhStretch, 0f..100f, String.format("%.1f", params.asinhStretch)) {
                            params = params.copy(asinhStretch = it)
                        }
                        DialRow("Exposure (EV)", params.exposure, -3f..4f, String.format("%+.2f EV", params.exposure)) {
                            params = params.copy(exposure = it)
                        }
                        DialRow("Sky Black Point", params.blackPoint, 0f..0.30f, "${(params.blackPoint * 100).toInt()}%") {
                            params = params.copy(blackPoint = it)
                        }
                        DialRow("Midtone Gamma", params.midtoneGamma, 0.35f..2.5f, String.format("%.2f", params.midtoneGamma)) {
                            params = params.copy(midtoneGamma = it)
                        }
                        DialRow("Highlight Protection (Star Cores)", params.highlightProtect, 0f..1f, "${(params.highlightProtect * 100).toInt()}%") {
                            params = params.copy(highlightProtect = it)
                        }
                        DialRow("Contrast", params.contrast, -0.5f..0.8f, String.format("%+.2f", params.contrast)) {
                            params = params.copy(contrast = it)
                        }
                    }
                    1 -> {
                        DialRow("Light Pollution Removal", params.lightPollution, 0f..1f, "${(params.lightPollution * 100).toInt()}%") {
                            params = params.copy(lightPollution = it)
                        }
                        DialRow("LP Background Smoothness", params.lpGridSmoothness, 0f..1f, "${(params.lpGridSmoothness * 100).toInt()}%") {
                            params = params.copy(lpGridSmoothness = it)
                        }
                        DialRow("Nebula & Galaxy Haze Lift", params.nebulaHazeBoost, 0f..1f, "${(params.nebulaHazeBoost * 100).toInt()}%") {
                            params = params.copy(nebulaHazeBoost = it)
                        }
                        HorizontalDivider()
                        Text("Star Sharpening & Trail Deconvolution", fontWeight = FontWeight.Bold, fontSize = 13.sp, color = MaterialTheme.colorScheme.primary)
                        DialRow("Deconvolution Strength", params.deconvStrength, 0f..1f, "${(params.deconvStrength * 100).toInt()}%") {
                            params = params.copy(deconvStrength = it)
                        }
                        DialRow("PSF Blur Radius", params.deconvRadius, 0.6f..4.0f, "${String.format("%.1f", params.deconvRadius)} px") {
                            params = params.copy(deconvRadius = it)
                        }
                        DialRow("Trail Correction (Ellipticity)", params.deconvEllipticity, 0f..0.85f, "${(params.deconvEllipticity * 100).toInt()}%") {
                            params = params.copy(deconvEllipticity = it)
                        }
                        DialRow("Trail Angle", params.deconvAngleDeg, 0f..180f, "${params.deconvAngleDeg.toInt()}°") {
                            params = params.copy(deconvAngleDeg = it)
                        }
                        DialRow("Deconvolution Iterations", params.deconvIterations.toFloat(), 0f..12f, "${params.deconvIterations}") {
                            params = params.copy(deconvIterations = it.toInt())
                        }
                        DialRow("Star Size Reduction (Reveal Haze)", params.starReduction, 0f..1f, "${(params.starReduction * 100).toInt()}%") {
                            params = params.copy(starReduction = it)
                        }
                    }
                    2 -> {
                        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                            Text("Auto Neutralize Sky Background", fontSize = 13.sp)
                            Switch(checked = params.autoNeutralizeBg, onCheckedChange = { params = params.copy(autoNeutralizeBg = it) })
                        }
                        DialRow("Temperature (Blue ↔ Warm)", params.temperature, -1f..1f, String.format("%+.2f", params.temperature)) {
                            params = params.copy(temperature = it)
                        }
                        DialRow("Tint (Green ↔ Magenta)", params.tint, -1f..1f, String.format("%+.2f", params.tint)) {
                            params = params.copy(tint = it)
                        }
                        DialRow("Color Saturation", params.saturation, 0f..2.5f, "${(params.saturation * 100).toInt()}%") {
                            params = params.copy(saturation = it)
                        }
                        DialRow("SCNR Green-Cast Removal", params.scnrGreen, 0f..1f, "${(params.scnrGreen * 100).toInt()}%") {
                            params = params.copy(scnrGreen = it)
                        }
                        DialRow("Chroma Noise Reduction", params.chromaDenoise, 0f..1f, "${(params.chromaDenoise * 100).toInt()}%") {
                            params = params.copy(chromaDenoise = it)
                        }
                        DialRow("Luminance Sky Denoise", params.lumaDenoise, 0f..1f, "${(params.lumaDenoise * 100).toInt()}%") {
                            params = params.copy(lumaDenoise = it)
                        }

                        HorizontalDivider()
                        OutlinedButton(
                            onClick = {
                                val freedMb = repo.clearCheckpointBuffers(project.id) / (1024 * 1024)
                                Toast.makeText(context, "Freed $freedMb MB of temporary checkpoints", Toast.LENGTH_SHORT).show()
                            },
                            modifier = Modifier.fillMaxWidth()
                        ) {
                            Icon(Icons.Default.CleaningServices, contentDescription = null, modifier = Modifier.size(16.dp))
                            Spacer(Modifier.width(6.dp))
                            Text("Free Temporary Checkpoint Storage")
                        }
                    }
                }
            }
        }
    }
}
