package com.darksky.stacker.ui.screens

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.darksky.stacker.model.FrameItem
import com.darksky.stacker.model.RejectReason
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.ui.components.FrameThumbnail
import com.darksky.stacker.ui.components.SharpnessChart

/** Every frame with what was measured, and a switch to overrule the automatic choice. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun FramesScreen(
    project: StackProject,
    running: Boolean,
    onSetOverride: (Int, Boolean?) -> Unit,
    onRestack: () -> Unit,
    onBack: () -> Unit
) {
    var onlyDropped by remember { mutableStateOf(false) }
    val frames = remember(project.lightFrames, onlyDropped) { project.lightFrames.withIndex().filter { !onlyDropped || (it.value.pass1Done && !it.value.stacked) } }
    val changes = project.pendingOverrides

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Frames") },
                navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back") } }
            )
        },
        bottomBar = {
            if (changes > 0 && !running) {
                Surface(color = MaterialTheme.colorScheme.surfaceContainerHigh) {
                    Row(Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp), verticalAlignment = Alignment.CenterVertically) {
                        Text(
                            if (changes == 1) "1 change is not in the stack yet" else "$changes changes are not in the stack yet",
                            Modifier.weight(1f),
                            style = MaterialTheme.typography.bodyMedium
                        )
                        Button(onClick = onRestack) { Text("Stack again") }
                    }
                }
            }
        }
    ) { padding ->
        LazyColumn(
            Modifier.fillMaxSize().padding(padding),
            contentPadding = PaddingValues(16.dp),
            verticalArrangement = Arrangement.spacedBy(4.dp)
        ) {
            item {
                Column(Modifier.padding(bottom = 8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    SharpnessChart(project.lightFrames.filter { it.pass1Done }, project.totalLightFrames, Modifier.fillMaxWidth().height(72.dp))
                    Text("Star size per frame, shorter is sharper", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        FilterChip(selected = !onlyDropped, onClick = { onlyDropped = false }, label = { Text("All ${project.totalLightFrames}") })
                        FilterChip(selected = onlyDropped, onClick = { onlyDropped = true }, label = { Text("Left out ${project.discardedCount}") })
                    }
                }
            }
            items(frames, key = { it.index }) { (i, frame) ->
                FrameRow(frame, isBase = i == project.referenceIndex, autoDiscard = project.autoDiscardBadFrames, enabled = !running) { keep ->
                    // Choosing what the automatic verdict already says goes back to automatic
                    val automatic = frame.copy(userOverrideKeep = null).isAccepted(project.autoDiscardBadFrames)
                    onSetOverride(i, keep.takeIf { it != automatic })
                }
            }
        }
    }
}

@Composable
private fun FrameRow(frame: FrameItem, isBase: Boolean, autoDiscard: Boolean, enabled: Boolean, onKeep: (Boolean) -> Unit) {
    val unusable = frame.rejectReason == RejectReason.DECODE_ERROR || frame.rejectReason == RejectReason.ALIGN_FAILED
    Row(Modifier.fillMaxWidth().padding(vertical = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        FrameThumbnail(frame, Modifier.size(72.dp, 48.dp))
        Column(Modifier.weight(1f).padding(horizontal = 12.dp)) {
            Text(frame.displayName + if (isBase) "  (base)" else "", style = MaterialTheme.typography.bodyMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            val good = frame.rejectReason == RejectReason.OK
            Text(
                when {
                    !frame.analyzed -> "Not measured yet"
                    good -> "Score ${frame.qualityScore.toInt()}, ${frame.starCount} stars, ${"%.1f".format(frame.medianFwhm)} px"
                    unusable -> frame.rejectReason.label
                    else -> "${frame.rejectReason.label}, score ${frame.qualityScore.toInt()}, ${"%.1f".format(frame.medianFwhm)} px"
                },
                style = MaterialTheme.typography.bodySmall,
                color = if (good) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.error
            )
        }
        // The base frame is what everything else lines up with, so it always stays
        Switch(checked = isBase || (!unusable && frame.isAccepted(autoDiscard)), onCheckedChange = onKeep, enabled = enabled && !isBase && !unusable)
    }
}
