package com.darksky.stacker.ui.screens

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.darksky.stacker.model.*
import com.darksky.stacker.ui.components.*

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun NewStackScreen(
    draft: StackProject,
    busy: Boolean,
    snackbar: SnackbarHostState,
    onChange: (StackProject) -> Unit,
    onPickFolder: (Uri) -> Unit,
    onPickFiles: (List<Uri>) -> Unit,
    onPickDarks: (List<Uri>) -> Unit,
    onClearDarks: () -> Unit,
    onPickFlats: (List<Uri>) -> Unit,
    onClearFlats: () -> Unit,
    onPaintMask: () -> Unit,
    onStart: () -> Unit,
    onBack: () -> Unit
) {
    val folder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { it?.let(onPickFolder) }
    val files = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { if (it.isNotEmpty()) onPickFiles(it) }
    val darks = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { if (it.isNotEmpty()) onPickDarks(it) }
    val flats = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { if (it.isNotEmpty()) onPickFlats(it) }
    var showDials by remember { mutableStateOf(false) }
    val n = draft.totalLightFrames

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("New stack") },
                navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") } }
            )
        },
        bottomBar = {
            Surface(color = MaterialTheme.colorScheme.surfaceContainerHigh) {
                Button(
                    onClick = onStart,
                    enabled = n > 0 && !busy,
                    modifier = Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp).height(52.dp)
                ) { Text(if (n > 0) "Stack $n frames" else "Choose photos to start") }
            }
        },
        snackbarHost = { SnackbarHost(snackbar) }
    ) { padding ->
        Column(
            Modifier.fillMaxSize().padding(padding).verticalScroll(rememberScrollState()).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Section("Photos", hint = if (n == 0) "RAW from Sony, Nikon, Canon, Fujifilm, Olympus, Panasonic, Pentax or DNG, or JPEG" else null) {
                if (n > 0) {
                    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        // A sample across the night is enough to recognise the set
                        val shown = if (n <= 8) draft.lightFrames else List(8) { draft.lightFrames[it * (n - 1) / 7] }
                        shown.forEach { FrameThumbnail(it, Modifier.size(84.dp, 56.dp)) }
                    }
                    Text("$n frames, ${draft.lightFrames.first().displayName} to ${draft.lightFrames.last().displayName}", style = MaterialTheme.typography.bodyMedium)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    if (n == 0) Button(onClick = { folder.launch(null) }, enabled = !busy) { Text("Choose folder") }
                    else FilledTonalButton(onClick = { folder.launch(null) }, enabled = !busy) { Text("Change folder") }
                    TextButton(onClick = { files.launch(arrayOf("*/*")) }, enabled = !busy) { Text("Choose files") }
                    if (busy) CircularProgressIndicator(Modifier.size(20.dp), strokeWidth = 2.dp)
                }
            }

            Section("What are you stacking?") {
                Column {
                    StackMode.entries.forEach { m -> ChoiceRow(m.label, m.subtitle, draft.mode == m) { onChange(draft.copy(mode = m)) } }
                }
                AnimatedVisibility(draft.mode == StackMode.FREEZE_GROUND) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(
                            if (draft.hasCustomSkyMask) "Using the horizon you painted." else "The horizon is found automatically.",
                            Modifier.weight(1f),
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                        TextButton(onClick = onPaintMask, enabled = n > 0) { Text(if (draft.hasCustomSkyMask) "Edit" else "Check or paint") }
                    }
                }
            }

            Section("Quality") {
                SingleChoiceSegmentedButtonRow(Modifier.fillMaxWidth()) {
                    ResolutionMode.entries.forEachIndexed { i, r ->
                        SegmentedButton(
                            selected = draft.resolutionMode == r,
                            onClick = { onChange(draft.copy(resolutionMode = r)) },
                            shape = SegmentedButtonDefaults.itemShape(i, ResolutionMode.entries.size)
                        ) { Text(r.label) }
                    }
                }
                Text(draft.resolutionMode.subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                if (draft.mode != StackMode.STAR_TRAILS) {
                    SwitchRow(
                        "Remove satellites and planes",
                        "Goes through the frames a second time. Works from 4 frames up.",
                        draft.useSigmaClip
                    ) { onChange(draft.copy(useSigmaClip = it)) }
                }
                SwitchRow("Leave out bad frames", "Soft, trailed or cloudy ones", draft.autoDiscardBadFrames) { onChange(draft.copy(autoDiscardBadFrames = it)) }
                if (draft.autoDiscardBadFrames) {
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        listOf(QualityPreset.LENIENT, QualityPreset.AUTO_BALANCED, QualityPreset.STRICT).forEach { q ->
                            FilterChip(
                                selected = draft.qualityPreset == q,
                                onClick = { onChange(draft.copy(qualityPreset = q, thresholds = QualityThresholds.forPreset(q))) },
                                label = { Text(q.label) }
                            )
                        }
                    }
                }
            }

            Section("Calibration frames", hint = "Optional. They clean up what the camera and lens add.") {
                CalibrationRow("Darks", "Lens cap on, same exposure and ISO. Removes hot pixels.", draft.darkFrames.size, busy, { darks.launch(arrayOf("*/*")) }, onClearDarks)
                CalibrationRow("Flats", "An evenly lit white surface, same lens, focus and aperture. Removes dark corners and dust spots.", draft.flatFrames.size, busy, { flats.launch(arrayOf("*/*")) }, onClearFlats)
            }

            Section("Name") {
                OutlinedTextField(value = draft.name, onValueChange = { onChange(draft.copy(name = it)) }, singleLine = true, modifier = Modifier.fillMaxWidth())
            }

            Expander("Fine-tune", showDials) { showDials = !showDials }
            AnimatedVisibility(showDials) { FineTune(draft, onChange) }
        }
    }
}

@Composable
private fun CalibrationRow(title: String, detail: String, count: Int, busy: Boolean, onAdd: () -> Unit, onClear: () -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f).padding(end = 12.dp)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        if (count > 0) TextButton(onClick = onClear) { Text("Remove $count") }
        else OutlinedButton(onClick = onAdd, enabled = !busy) { Text("Add") }
    }
}

@Composable
private fun FineTune(draft: StackProject, onChange: (StackProject) -> Unit) {
    fun limits(t: QualityThresholds) = onChange(draft.copy(thresholds = t, qualityPreset = QualityPreset.CUSTOM))
    val t = draft.thresholds
    val d = QualityThresholds()
    Section("Limits for leaving a frame out") {
        Dial("Largest star size", t.maxFwhm, 1.5f..12f, "%.1f px".format(t.maxFwhm), default = d.maxFwhm) { limits(t.copy(maxFwhm = it)) }
        Dial("Most star trailing", t.maxEccentricity, 0.3f..0.95f, "%.2f".format(t.maxEccentricity), default = d.maxEccentricity) { limits(t.copy(maxEccentricity = it)) }
        Dial("Fewest stars", t.minStars.toFloat(), 4f..100f, "${t.minStars}", default = d.minStars.toFloat()) { limits(t.copy(minStars = it.toInt())) }
        Dial("Brightest sky", t.maxSkyBackground, 0.05f..0.75f, "${(t.maxSkyBackground * 100).toInt()}%", default = d.maxSkyBackground) { limits(t.copy(maxSkyBackground = it)) }
        HorizontalDivider()
        Dial("Satellite rejection (lower removes more)", draft.sigmaKappa, 1.5f..4f, "%.1f σ".format(draft.sigmaKappa), default = 2.5f) { onChange(draft.copy(sigmaKappa = it)) }
        Dial("Horizon softness", draft.skyMaskFeatherPx, 0f..64f, "${draft.skyMaskFeatherPx.toInt()} px", default = 18f) { onChange(draft.copy(skyMaskFeatherPx = it)) }
        HorizontalDivider()
        Column {
            Text("Alignment", style = MaterialTheme.typography.bodyMedium)
            ChoiceRow("Wide-angle", "Projective, right for nearly every lens", draft.alignmentModel == AlignmentModel.HOMOGRAPHY) { onChange(draft.copy(alignmentModel = AlignmentModel.HOMOGRAPHY)) }
            ChoiceRow("Telephoto", "Affine, steadier when only a few stars are visible", draft.alignmentModel == AlignmentModel.AFFINE) { onChange(draft.copy(alignmentModel = AlignmentModel.AFFINE)) }
        }
    }
}
