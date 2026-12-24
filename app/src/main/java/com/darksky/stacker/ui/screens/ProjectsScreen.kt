package com.darksky.stacker.ui.screens

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.*
import com.darksky.stacker.service.ServiceLiveState
import com.darksky.stacker.service.StackingForegroundService
import com.darksky.stacker.service.formatDuration
import com.darksky.stacker.ui.components.SharpnessChart
import com.darksky.stacker.ui.components.Stat
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

@Composable
fun ProjectsScreen(
    projects: List<StackProject>?,
    repo: ProjectRepository,
    onNewStack: () -> Unit,
    onStart: (StackProject) -> Unit,
    onPause: () -> Unit,
    onOpenEditor: (StackProject) -> Unit,
    onOpenFrames: (StackProject) -> Unit,
    onRestack: (StackProject) -> Unit,
    onDelete: (StackProject) -> Unit
) {
    val live by StackingForegroundService.liveState.collectAsState()
    Box(Modifier.fillMaxSize()) {
        when {
            projects == null -> Unit // still loading: a blank moment is calmer than a flash of "nothing here"
            projects.isEmpty() -> EmptyState(onNewStack, Modifier.align(Alignment.Center))
            else -> {
                LazyColumn(
                    Modifier.fillMaxSize(),
                    contentPadding = PaddingValues(start = 16.dp, top = 8.dp, end = 16.dp, bottom = 96.dp),
                    verticalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    items(projects, key = { it.id }) { p ->
                        if (live.isRunning && live.activeProjectId == p.id) {
                            RunningCard(live, onPause, onOpenFrames = { onOpenFrames(p) })
                        } else {
                            ProjectCard(p, repo, { onStart(p) }, { onOpenEditor(p) }, { onOpenFrames(p) }, { onRestack(p) }, { onDelete(p) })
                        }
                    }
                }
                ExtendedFloatingActionButton(
                    onClick = onNewStack,
                    icon = { Icon(Icons.Default.Add, contentDescription = null) },
                    text = { Text("New stack") },
                    modifier = Modifier.align(Alignment.BottomEnd).padding(16.dp)
                )
            }
        }
    }
}

@Composable
private fun EmptyState(onNewStack: () -> Unit, modifier: Modifier) {
    Column(modifier.padding(32.dp), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Text("Stack your first night", style = MaterialTheme.typography.headlineSmall)
        Text(
            "Pick a folder of RAW or JPEG photos taken one after another. DarkSky finds the stars, lines them up and averages the noise away.",
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center
        )
        Button(onClick = onNewStack) { Text("New stack") }
    }
}

/** The stack in progress, with the picture building up as frames are added. */
@Composable
private fun RunningCard(live: ServiceLiveState, onPause: () -> Unit, onOpenFrames: () -> Unit) {
    val view by StackingForegroundService.liveView.collectAsState()
    Surface(color = MaterialTheme.colorScheme.surfaceContainerHigh, shape = MaterialTheme.shapes.large) {
        Column {
            view?.let {
                Image(
                    it.asImageBitmap(),
                    contentDescription = "The stack so far",
                    contentScale = ContentScale.Crop,
                    modifier = Modifier.fillMaxWidth().aspectRatio(maxOf(it.width.toFloat() / it.height, 1.2f))
                )
            }
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Column {
                    Text(live.projectName, style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    Text(live.phaseLabel, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                LinearProgressIndicator(progress = { live.overallProgress }, modifier = Modifier.fillMaxWidth())
                Row(horizontalArrangement = Arrangement.SpaceBetween, modifier = Modifier.fillMaxWidth()) {
                    Stat("${live.acceptedCount}", "stacked")
                    Stat("${live.discardedCount}", "left out")
                    Stat(if (live.etaSeconds > 0) formatDuration(live.etaSeconds) else "–", "remaining")
                    Stat(live.thermalLabel, "phone")
                }
                if (live.history.size >= 2) {
                    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        SharpnessChart(live.history, live.totalFrames, Modifier.fillMaxWidth().height(40.dp))
                        Text("Star size per frame, shorter is sharper", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    FilledTonalButton(onClick = onPause, enabled = !live.pauseRequested, modifier = Modifier.weight(1f)) {
                        Text(if (live.pauseRequested) "Pausing after this frame" else "Pause")
                    }
                    if (live.history.isNotEmpty()) TextButton(onClick = onOpenFrames) { Text("Frames") }
                }
            }
        }
    }
}

@Composable
private fun ProjectCard(
    project: StackProject,
    repo: ProjectRepository,
    onStart: () -> Unit,
    onOpenEditor: () -> Unit,
    onOpenFrames: () -> Unit,
    onRestack: () -> Unit,
    onDelete: () -> Unit
) {
    var menuOpen by remember { mutableStateOf(false) }
    var confirmDelete by remember { mutableStateOf(false) }
    var confirmRestack by remember { mutableStateOf(false) }
    val finished = project.status == ProjectStatus.COMPLETED
    val cover by produceState<Bitmap?>(null, project.id, project.updatedAtMs) {
        if (finished) value = withContext(Dispatchers.IO) { repo.coverFile(project.id).takeIf { it.exists() }?.let { BitmapFactory.decodeFile(it.path) } }
    }

    Surface(
        onClick = if (finished) onOpenEditor else onStart,
        color = MaterialTheme.colorScheme.surfaceContainer,
        shape = MaterialTheme.shapes.large
    ) {
        Column {
            cover?.let {
                Image(
                    it.asImageBitmap(),
                    contentDescription = null,
                    contentScale = ContentScale.Crop,
                    modifier = Modifier.fillMaxWidth().aspectRatio(2.1f).background(Color.Black)
                )
            }
            Row(Modifier.padding(start = 16.dp, top = 12.dp, bottom = 12.dp, end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(project.name, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    Text(
                        when (project.status) {
                            ProjectStatus.COMPLETED -> "${project.acceptedCount} of ${project.totalLightFrames} frames, ${project.mode.label.lowercase()}"
                            ProjectStatus.DRAFT -> "${project.totalLightFrames} frames, ready to stack"
                            ProjectStatus.FAILED -> project.lastError ?: "Stopped"
                            else -> "Paused at ${(project.overallProgress() * 100).toInt()}%"
                        },
                        style = MaterialTheme.typography.bodySmall,
                        color = if (project.status == ProjectStatus.FAILED) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    if (finished && project.lastError != null) {
                        Text(project.lastError, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                if (!finished) {
                    TextButton(onClick = onStart) {
                        Text(if (project.hasProgress) "Resume" else if (project.status == ProjectStatus.FAILED) "Try again" else "Start")
                    }
                }
                Box {
                    IconButton(onClick = { menuOpen = true }) { Icon(Icons.Default.MoreVert, contentDescription = "More for ${project.name}") }
                    DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
                        if (project.lightFrames.any { it.analyzed }) {
                            DropdownMenuItem(text = { Text("Review frames") }, onClick = { menuOpen = false; onOpenFrames() })
                        }
                        if (finished) DropdownMenuItem(text = { Text("Stack again") }, onClick = { menuOpen = false; confirmRestack = true })
                        DropdownMenuItem(text = { Text("Delete") }, onClick = { menuOpen = false; confirmDelete = true })
                    }
                }
            }
        }
    }

    if (confirmRestack) {
        AlertDialog(
            onDismissRequest = { confirmRestack = false },
            title = { Text("Stack ${project.name} again?") },
            text = { Text("The current result stays until the new one is ready, then it is replaced. Your edits are re-tuned to the new stack.") },
            confirmButton = { TextButton(onClick = { confirmRestack = false; onRestack() }) { Text("Stack again") } },
            dismissButton = { TextButton(onClick = { confirmRestack = false }) { Text("Cancel") } }
        )
    }
    if (confirmDelete) {
        AlertDialog(
            onDismissRequest = { confirmDelete = false },
            title = { Text("Delete ${project.name}?") },
            text = { Text("The stack and its edits are deleted. Your original photos and anything you exported are not touched.") },
            confirmButton = { TextButton(onClick = { confirmDelete = false; onDelete() }) { Text("Delete", color = MaterialTheme.colorScheme.error) } },
            dismissButton = { TextButton(onClick = { confirmDelete = false }) { Text("Cancel") } }
        )
    }
}
