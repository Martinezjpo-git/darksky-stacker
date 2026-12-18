package com.darksky.stacker.ui.screens

import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.documentfile.provider.DocumentFile
import com.darksky.stacker.model.*
import java.text.SimpleDateFormat
import java.util.*

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun NewStackScreen(
    initialProject: StackProject?,
    onBack: () -> Unit,
    onOpenSkyMaskPainter: (StackProject) -> Unit,
    onCreateAndStart: (StackProject) -> Unit
) {
    val context = LocalContext.current
    val defaultName = remember {
        "DarkSky " + SimpleDateFormat("MMM dd HH:mm", Locale.getDefault()).format(Date())
    }

    var projectId by remember { mutableStateOf(initialProject?.id ?: UUID.randomUUID().toString().take(8)) }
    var name by remember { mutableStateOf(initialProject?.name ?: defaultName) }
    var lightFrames by remember { mutableStateOf(initialProject?.lightFrames ?: emptyList()) }
    var darkFrames by remember { mutableStateOf(initialProject?.darkFrames ?: emptyList()) }
    var mode by remember { mutableStateOf(initialProject?.mode ?: StackMode.FREEZE_GROUND) }
    var resolutionMode by remember { mutableStateOf(initialProject?.resolutionMode ?: ResolutionMode.FAST_10MP) }
    var useSigmaClip by remember { mutableStateOf(initialProject?.useSigmaClip ?: true) }
    var sigmaKappa by remember { mutableStateOf(initialProject?.sigmaKappa ?: 2.5f) }
    var alignmentModel by remember { mutableStateOf(initialProject?.alignmentModel ?: AlignmentModel.HOMOGRAPHY) }
    var skyMaskFeatherPx by remember { mutableStateOf(initialProject?.skyMaskFeatherPx ?: 18f) }
    var hasCustomSkyMask by remember { mutableStateOf(initialProject?.hasCustomSkyMask ?: false) }

    var autoDiscard by remember { mutableStateOf(initialProject?.autoDiscardBadFrames ?: true) }
    var qualityPreset by remember { mutableStateOf(initialProject?.qualityPreset ?: QualityPreset.AUTO_BALANCED) }
    var thresholds by remember { mutableStateOf(initialProject?.thresholds ?: QualityThresholds()) }
    var showAdvancedDials by remember { mutableStateOf(false) }

    fun queryDisplayName(uri: Uri): String {
        context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) return c.getString(0) ?: "frame"
        }
        return uri.lastPathSegment?.substringAfterLast('/') ?: "frame"
    }

    fun persistPermission(uri: Uri) {
        runCatching {
            context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
    }

    val pickLightFilesLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
        if (uris.isNotEmpty()) {
            lightFrames = uris.map { u ->
                persistPermission(u)
                FrameItem(uriString = u.toString(), displayName = queryDisplayName(u))
            }.sortedBy { it.displayName }
        }
    }

    val pickLightFolderLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { treeUri ->
        if (treeUri != null) {
            persistPermission(treeUri)
            val doc = DocumentFile.fromTreeUri(context, treeUri)
            val allowedExt = setOf(
                "arw", "srf", "sr2", "nef", "nrw", "cr3", "cr2", "crw",
                "dng", "orf", "raf", "rw2", "pef", "srw", "rwl",
                "hif", "heif", "heic", "jpg", "jpeg", "png"
            )
            val files = doc?.listFiles()
                ?.filter { it.isFile && (it.name?.substringAfterLast('.', "")?.lowercase() in allowedExt) }
                ?.sortedBy { it.name }
                ?.map { FrameItem(uriString = it.uri.toString(), displayName = it.name ?: "frame") }
                ?: emptyList()
            if (files.isNotEmpty()) lightFrames = files
        }
    }

    val pickDarkFilesLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
        if (uris.isNotEmpty()) {
            darkFrames = uris.map { u ->
                persistPermission(u)
                FrameItem(uriString = u.toString(), displayName = queryDisplayName(u), isDark = true)
            }
        }
    }

    fun buildDraft(): StackProject = StackProject(
        id = projectId,
        name = name.ifBlank { defaultName },
        mode = mode,
        resolutionMode = resolutionMode,
        useSigmaClip = useSigmaClip,
        sigmaKappa = sigmaKappa,
        alignmentModel = alignmentModel,
        skyMaskFeatherPx = skyMaskFeatherPx,
        hasCustomSkyMask = hasCustomSkyMask,
        autoDiscardBadFrames = autoDiscard,
        qualityPreset = qualityPreset,
        thresholds = thresholds,
        lightFrames = lightFrames,
        darkFrames = darkFrames,
        referenceIndex = lightFrames.size / 2
    )

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("New DarkSky Stack") },
                navigationIcon = {
                    IconButton(onClick = onBack) { Icon(Icons.Default.ArrowBack, contentDescription = "Back") }
                }
            )
        }
    ) { padding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
                .verticalScroll(rememberScrollState())
                .padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            OutlinedTextField(
                value = name,
                onValueChange = { name = it },
                label = { Text("Project Name") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth()
            )

            // Step 1: Photos
            Card(shape = RoundedCornerShape(14.dp)) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    Text("1. Select RAW / Photo Frames", fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    Text(
                        if (lightFrames.isEmpty()) "Supports Sony .ARW/.HIF, Nikon Zf .NEF, Canon .CR3/.CR2, .DNG, Fuji .RAF, JPEG (internal or USB-C card reader)"
                        else "${lightFrames.size} light frames selected (Base: ${lightFrames[lightFrames.size / 2].displayName})",
                        fontSize = 12.sp,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Button(
                            onClick = { pickLightFolderLauncher.launch(null) },
                            modifier = Modifier.weight(1f)
                        ) {
                            Icon(Icons.Default.FolderOpen, contentDescription = null, modifier = Modifier.size(16.dp))
                            Spacer(Modifier.width(6.dp))
                            Text("Pick Folder")
                        }
                        OutlinedButton(
                            onClick = { pickLightFilesLauncher.launch(arrayOf("*/*")) },
                            modifier = Modifier.weight(1f)
                        ) {
                            Icon(Icons.Default.PhotoLibrary, contentDescription = null, modifier = Modifier.size(16.dp))
                            Spacer(Modifier.width(6.dp))
                            Text("Pick Files")
                        }
                    }

                    OutlinedButton(
                        onClick = { pickDarkFilesLauncher.launch(arrayOf("*/*")) },
                        modifier = Modifier.fillMaxWidth()
                    ) {
                        Icon(Icons.Default.NightsStay, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text(
                            if (darkFrames.isEmpty()) "Optional: Add Dark Frames (Thermal Noise)"
                            else "${darkFrames.size} Dark Frames Added"
                        )
                    }
                }
            }

            // Step 2: Stacking Mode & Sky Mask
            Card(shape = RoundedCornerShape(14.dp)) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("2. Stacking Mode", fontWeight = FontWeight.Bold, fontSize = 15.sp)
                    StackMode.entries.forEach { m ->
                        Row(
                            Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            RadioButton(selected = mode == m, onClick = { mode = m })
                            Column(Modifier.padding(start = 6.dp)) {
                                Text(m.label, fontWeight = FontWeight.Medium, fontSize = 14.sp)
                                Text(m.subtitle, fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                            }
                        }
                    }

                    if (mode == StackMode.FREEZE_GROUND) {
                        FilledTonalButton(
                            onClick = { onOpenSkyMaskPainter(buildDraft()) },
                            enabled = lightFrames.isNotEmpty(),
                            modifier = Modifier.fillMaxWidth()
                        ) {
                            Icon(Icons.Default.Brush, contentDescription = null, modifier = Modifier.size(18.dp))
                            Spacer(Modifier.width(8.dp))
                            Text(if (hasCustomSkyMask) "Edit Sky Mask (Painted ✓)" else "Paint Sky Mask (S-Pen / Finger)")
                        }
                    }
                }
            }

            // Step 3: Resolution, Auto-Discard & Quality Dials
            Card(shape = RoundedCornerShape(14.dp)) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    Text("3. Smart Automation & Quality", fontWeight = FontWeight.Bold, fontSize = 15.sp)

                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        ResolutionMode.entries.forEach { rm ->
                            FilterChip(
                                selected = resolutionMode == rm,
                                onClick = { resolutionMode = rm },
                                label = { Text(if (rm.halfSize) "Fast 10 MP" else "Full 42 MP") },
                                modifier = Modifier.weight(1f)
                            )
                        }
                    }

                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text("Remove Planes & Satellites", fontWeight = FontWeight.Medium, fontSize = 14.sp)
                            Text("2-pass sigma-clipping outlier rejection", fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                        Switch(checked = useSigmaClip, onCheckedChange = { useSigmaClip = it })
                    }

                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text("Auto-Discard Blurry / Trailed Frames", fontWeight = FontWeight.Medium, fontSize = 14.sp)
                            Text("Scores star FWHM, trailing & clouds per frame", fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                        Switch(checked = autoDiscard, onCheckedChange = { autoDiscard = it })
                    }

                    if (autoDiscard) {
                        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            listOf(QualityPreset.AUTO_BALANCED, QualityPreset.STRICT, QualityPreset.LENIENT).forEach { qp ->
                                FilterChip(
                                    selected = qualityPreset == qp,
                                    onClick = {
                                        qualityPreset = qp
                                        thresholds = QualityThresholds.forPreset(qp)
                                    },
                                    label = { Text(qp.label.substringBefore(" "), fontSize = 12.sp) }
                                )
                            }
                        }
                    }

                    TextButton(onClick = { showAdvancedDials = !showAdvancedDials }) {
                        Icon(if (showAdvancedDials) Icons.Default.ExpandLess else Icons.Default.Tune, contentDescription = null)
                        Spacer(Modifier.width(6.dp))
                        Text(if (showAdvancedDials) "Hide Manual Stacking Dials" else "Tweak All Stacking & Quality Dials")
                    }

                    if (showAdvancedDials) {
                        HorizontalDivider()
                        DialRow("Max Blur (Star FWHM)", thresholds.maxFwhm, 3f..16f, "${String.format("%.1f", thresholds.maxFwhm)} px") {
                            qualityPreset = QualityPreset.CUSTOM
                            thresholds = thresholds.copy(maxFwhm = it)
                        }
                        DialRow("Max Star Trailing (Eccentricity)", thresholds.maxEccentricity, 0.25f..0.90f, String.format("%.2f", thresholds.maxEccentricity)) {
                            qualityPreset = QualityPreset.CUSTOM
                            thresholds = thresholds.copy(maxEccentricity = it)
                        }
                        DialRow("Min Stars Required", thresholds.minStars.toFloat(), 4f..40f, "${thresholds.minStars}") {
                            qualityPreset = QualityPreset.CUSTOM
                            thresholds = thresholds.copy(minStars = it.toInt())
                        }
                        DialRow("Cloud / Bright Sky Cutoff", thresholds.maxSkyBackground, 0.10f..0.75f, "${(thresholds.maxSkyBackground * 100).toInt()}%") {
                            qualityPreset = QualityPreset.CUSTOM
                            thresholds = thresholds.copy(maxSkyBackground = it)
                        }
                        DialRow("Sigma-Clip Strength (κ)", sigmaKappa, 1.5f..4.0f, "${String.format("%.1f", sigmaKappa)}σ") {
                            sigmaKappa = it
                        }
                        DialRow("Horizon Mask Feather", skyMaskFeatherPx, 0f..48f, "${skyMaskFeatherPx.toInt()} px") {
                            skyMaskFeatherPx = it
                        }
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            AlignmentModel.entries.forEach { am ->
                                FilterChip(
                                    selected = alignmentModel == am,
                                    onClick = { alignmentModel = am },
                                    label = { Text(am.label, fontSize = 11.sp) }
                                )
                            }
                        }
                    }
                }
            }

            Button(
                onClick = { onCreateAndStart(buildDraft()) },
                enabled = lightFrames.isNotEmpty(),
                modifier = Modifier.fillMaxWidth().height(52.dp)
            ) {
                Icon(Icons.Default.RocketLaunch, contentDescription = null)
                Spacer(Modifier.width(8.dp))
                Text("Start Background Stack (${lightFrames.size} Frames)", fontWeight = FontWeight.Bold)
            }
        }
    }
}

@Composable
internal fun DialRow(
    label: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    valueText: String,
    onValueChange: (Float) -> Unit
) {
    Column {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            Text(label, fontSize = 12.sp)
            Text(valueText, fontSize = 12.sp, fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.primary)
        }
        Slider(value = value.coerceIn(range.start, range.endInclusive), onValueChange = onValueChange, valueRange = range)
    }
}
