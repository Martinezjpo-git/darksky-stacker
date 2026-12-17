package com.darksky.stacker.ui.screens

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.darksky.stacker.model.*
import com.darksky.stacker.service.ServiceLiveState

@Composable
fun ProjectsScreen(
    projects: List<StackProject>,
    liveState: ServiceLiveState,
    onNewStack: () -> Unit,
    onStartOrResume: (StackProject) -> Unit,
    onPause: () -> Unit,
    onOpenEditor: (StackProject) -> Unit,
    onInspectFrames: (StackProject) -> Unit,
    onDeleteProject: (StackProject) -> Unit
) {
    Box(modifier = Modifier.fillMaxSize()) {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            contentPadding = PaddingValues(16.dp, 12.dp, 16.dp, 88.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            if (liveState.isRunning && liveState.activeProjectId != null) {
                item {
                    ActiveStackBanner(liveState = liveState, onPause = onPause)
                }
            }

            if (projects.isEmpty()) {
                item {
                    EmptyProjectsCard(onNewStack = onNewStack)
                }
            } else {
                items(projects, key = { it.id }) { proj ->
                    val isThisActive = liveState.isRunning && liveState.activeProjectId == proj.id
                    ProjectCard(
                        project = proj,
                        isRunningNow = isThisActive,
                        liveState = if (isThisActive) liveState else null,
                        onStartOrResume = { onStartOrResume(proj) },
                        onPause = onPause,
                        onOpenEditor = { onOpenEditor(proj) },
                        onInspectFrames = { onInspectFrames(proj) },
                        onDelete = { onDeleteProject(proj) }
                    )
                }
            }
        }

        ExtendedFloatingActionButton(
            onClick = onNewStack,
            icon = { Icon(Icons.Default.Add, contentDescription = null) },
            text = { Text("New Stack") },
            modifier = Modifier
                .align(Alignment.BottomEnd)
                .padding(16.dp)
        )
    }
}

@Composable
private fun ActiveStackBanner(liveState: ServiceLiveState, onPause: () -> Unit) {
    Card(
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.primaryContainer),
        shape = RoundedCornerShape(16.dp)
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("Stacking in Background", fontSize = 11.sp, color = MaterialTheme.colorScheme.primary)
                    Text(liveState.projectName, fontWeight = FontWeight.Bold, fontSize = 16.sp)
                }
                AssistChip(
                    onClick = {},
                    label = { Text(liveState.thermalStatusLabel, fontSize = 11.sp) }
                )
            }
            Text(liveState.phaseLabel, fontSize = 13.sp)
            LinearProgressIndicator(
                progress = { liveState.overallProgress.coerceIn(0f, 1f) },
                modifier = Modifier.fillMaxWidth()
            )
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                val etaText = if (liveState.etaSeconds > 0) "ETA ${liveState.etaSeconds / 60}m ${liveState.etaSeconds % 60}s" else "Calculating ETA..."
                Text(
                    "Kept ${liveState.acceptedCount} • Discarded ${liveState.discardedCount} • $etaText",
                    fontSize = 12.sp,
                    color = MaterialTheme.colorScheme.onPrimaryContainer
                )
                FilledTonalButton(onClick = onPause) {
                    Icon(Icons.Default.Pause, contentDescription = null, modifier = Modifier.size(16.dp))
                    Spacer(Modifier.width(4.dp))
                    Text("Pause")
                }
            }
        }
    }
}

@Composable
private fun EmptyProjectsCard(onNewStack: () -> Unit) {
    Card(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface)
    ) {
        Column(
            Modifier.padding(24.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Icon(Icons.Default.AutoAwesome, contentDescription = null, tint = MaterialTheme.colorScheme.primary, modifier = Modifier.size(44.dp))
            Text("Ready for Dark Skies", fontWeight = FontWeight.Bold, fontSize = 18.sp)
            Text(
                "Pick your Sony .ARW or RAW night photos to stack Milky Way landscapes, deep-sky nebulae, or star trails — right on your phone with background Pause & Resume.",
                fontSize = 13.sp,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            Button(onClick = onNewStack) {
                Icon(Icons.Default.AddPhotoAlternate, contentDescription = null)
                Spacer(Modifier.width(8.dp))
                Text("Create First Stack")
            }
        }
    }
}

@Composable
private fun ProjectCard(
    project: StackProject,
    isRunningNow: Boolean,
    liveState: ServiceLiveState?,
    onStartOrResume: () -> Unit,
    onPause: () -> Unit,
    onOpenEditor: () -> Unit,
    onInspectFrames: () -> Unit,
    onDelete: () -> Unit
) {
    var confirmDelete by remember { mutableStateOf(false) }
    val progress = liveState?.overallProgress ?: project.overallProgress()

    Card(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface)
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(project.name, fontWeight = FontWeight.Bold, fontSize = 16.sp)
                    Text(
                        "${project.mode.label} • ${project.totalLightFrames} lights" +
                            (if (project.darkFrames.isNotEmpty()) " + ${project.darkFrames.size} darks" else "") +
                            " • ${if (project.resolutionMode.halfSize) "10 MP" else "Full Res"}",
                        fontSize = 12.sp,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
                val badgeColor = when (project.status) {
                    ProjectStatus.COMPLETED -> Color(0xFF065F46)
                    ProjectStatus.PAUSED, ProjectStatus.THERMAL_PAUSED -> Color(0xFF78350F)
                    ProjectStatus.FAILED -> Color(0xFF7F1D1D)
                    else -> MaterialTheme.colorScheme.surfaceVariant
                }
                Surface(color = badgeColor, shape = RoundedCornerShape(8.dp)) {
                    Text(
                        if (isRunningNow) "Running" else project.status.label,
                        fontSize = 11.sp,
                        modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp)
                    )
                }
            }

            if (progress > 0f && project.status != ProjectStatus.COMPLETED) {
                LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth())
                Text(
                    "Progress ${(progress * 100).toInt()}% • Kept ${project.acceptedCount} • Auto-discarded ${project.discardedCount}",
                    fontSize = 11.sp,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            } else if (project.status == ProjectStatus.COMPLETED) {
                Text(
                    "Stacked ${project.acceptedCount}/${project.totalLightFrames} frames" +
                        (if (project.discardedCount > 0) " (${project.discardedCount} blurry/trailed auto-discarded)" else ""),
                    fontSize = 12.sp,
                    color = MaterialTheme.colorScheme.tertiary
                )
            }

            project.lastError?.let {
                Text("Error: $it", fontSize = 12.sp, color = MaterialTheme.colorScheme.error)
            }

            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                if (project.status == ProjectStatus.COMPLETED) {
                    Button(onClick = onOpenEditor, modifier = Modifier.weight(1f)) {
                        Icon(Icons.Default.Tune, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text("Dark Sky Studio")
                    }
                } else if (isRunningNow) {
                    FilledTonalButton(onClick = onPause, modifier = Modifier.weight(1f)) {
                        Icon(Icons.Default.Pause, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text("Pause")
                    }
                } else {
                    Button(onClick = onStartOrResume, modifier = Modifier.weight(1f)) {
                        Icon(Icons.Default.PlayArrow, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text(if (project.status == ProjectStatus.PAUSED) "Resume" else "Start Stack")
                    }
                }

                if (project.lightFrames.any { it.analyzed }) {
                    OutlinedButton(onClick = onInspectFrames) {
                        Icon(Icons.Default.Checklist, contentDescription = "Inspect Frame Quality", modifier = Modifier.size(18.dp))
                    }
                }
                IconButton(onClick = { confirmDelete = true }) {
                    Icon(Icons.Default.DeleteOutline, contentDescription = "Delete Project")
                }
            }
        }
    }

    if (confirmDelete) {
        AlertDialog(
            onDismissRequest = { confirmDelete = false },
            title = { Text("Delete '${project.name}'?") },
            text = { Text("This deletes the project checkpoints and stacked output. Your original RAW photos are never touched.") },
            confirmButton = {
                TextButton(onClick = { confirmDelete = false; onDelete() }) { Text("Delete") }
            },
            dismissButton = {
                TextButton(onClick = { confirmDelete = false }) { Text("Cancel") }
            }
        )
    }
}
