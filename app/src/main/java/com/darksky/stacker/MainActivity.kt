package com.darksky.stacker

import android.Manifest
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.service.StackingForegroundService
import com.darksky.stacker.ui.screens.*
import com.darksky.stacker.ui.theme.DarkSkyTheme

sealed class AppRoute {
    data object Home : AppRoute()
    data class NewStack(val draft: StackProject? = null) : AppRoute()
    data class SkyMaskPainter(val draft: StackProject) : AppRoute()
    data class Editor(val projectId: String) : AppRoute()
    data class FrameInspector(val projectId: String) : AppRoute()
}

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            DarkSkyAppRoot()
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun DarkSkyAppRoot() {
    val context = LocalContext.current
    val repo = remember { ProjectRepository(context) }

    var redNightMode by remember { mutableStateOf(false) }
    var homeTab by remember { mutableIntStateOf(0) } // 0 = Projects, 1 = Sky Map
    var route by remember { mutableStateOf<AppRoute>(AppRoute.Home) }
    var projects by remember { mutableStateOf(repo.listProjects()) }
    val liveState by StackingForegroundService.liveState.collectAsState()

    val notifPermLauncher = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) {}
    LaunchedEffect(Unit) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            notifPermLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
    }

    // Refresh project list whenever background service state updates
    LaunchedEffect(liveState.status, liveState.currentFrame, liveState.isRunning) {
        projects = repo.listProjects()
    }

    DarkSkyTheme(redNightMode = redNightMode) {
        when (val r = route) {
            is AppRoute.Home -> {
                Scaffold(
                    topBar = {
                        TopAppBar(
                            title = {
                                Text(
                                    if (homeTab == 0) "DarkSky Stacker" else "Live Sky Map",
                                    fontWeight = FontWeight.Bold
                                )
                            },
                            actions = {
                                IconButton(onClick = { redNightMode = !redNightMode }) {
                                    Icon(
                                        Icons.Default.Visibility,
                                        contentDescription = "Toggle Red Night-Vision Mode",
                                        tint = if (redNightMode) Color(0xFFEF4444) else MaterialTheme.colorScheme.onSurfaceVariant
                                    )
                                }
                            }
                        )
                    },
                    bottomBar = {
                        NavigationBar {
                            NavigationBarItem(
                                selected = homeTab == 0,
                                onClick = { homeTab = 0 },
                                icon = { Icon(Icons.Default.Layers, contentDescription = null) },
                                label = { Text("Stacks") }
                            )
                            NavigationBarItem(
                                selected = homeTab == 1,
                                onClick = { homeTab = 1 },
                                icon = { Icon(Icons.Default.Explore, contentDescription = null) },
                                label = { Text("Sky Map") }
                            )
                        }
                    }
                ) { padding ->
                    Box(Modifier.fillMaxSize().padding(padding)) {
                        if (homeTab == 0) {
                            ProjectsScreen(
                                projects = projects,
                                liveState = liveState,
                                onNewStack = { route = AppRoute.NewStack(null) },
                                onStartOrResume = { proj ->
                                    StackingForegroundService.startOrResume(context, proj.id)
                                },
                                onPause = { StackingForegroundService.requestPause(context) },
                                onOpenEditor = { proj -> route = AppRoute.Editor(proj.id) },
                                onInspectFrames = { proj -> route = AppRoute.FrameInspector(proj.id) },
                                onDeleteProject = { proj ->
                                    repo.deleteProject(proj.id)
                                    projects = repo.listProjects()
                                }
                            )
                        } else {
                            SkyMapScreen()
                        }
                    }
                }
            }

            is AppRoute.NewStack -> {
                NewStackScreen(
                    initialProject = r.draft,
                    onBack = { route = AppRoute.Home },
                    onOpenSkyMaskPainter = { draft ->
                        route = AppRoute.SkyMaskPainter(draft)
                    },
                    onCreateAndStart = { proj ->
                        repo.saveProject(proj)
                        projects = repo.listProjects()
                        StackingForegroundService.startOrResume(context, proj.id)
                        route = AppRoute.Home
                    }
                )
            }

            is AppRoute.SkyMaskPainter -> {
                SkyMaskPainterScreen(
                    project = r.draft,
                    existingMask = repo.loadSkyMaskUiGrid(r.draft.id),
                    onSaveMask = { arr, w, h ->
                        repo.saveSkyMaskUiGrid(r.draft.id, arr, w, h)
                        route = AppRoute.NewStack(r.draft.copy(hasCustomSkyMask = true))
                    },
                    onBack = { route = AppRoute.NewStack(r.draft) }
                )
            }

            is AppRoute.Editor -> {
                val proj = repo.loadProject(r.projectId)
                if (proj != null) {
                    DarkSkyEditorScreen(
                        project = proj,
                        repo = repo,
                        onSaveParams = { updatedParams ->
                            repo.loadProject(r.projectId)?.let { latest ->
                                repo.saveProject(latest.copy(editParams = updatedParams))
                            }
                        },
                        onBack = {
                            projects = repo.listProjects()
                            route = AppRoute.Home
                        }
                    )
                } else {
                    route = AppRoute.Home
                }
            }

            is AppRoute.FrameInspector -> {
                val proj = repo.loadProject(r.projectId)
                if (proj != null) {
                    FrameQualityInspectorScreen(
                        project = proj,
                        onToggleOverride = { idx, keep ->
                            val updated = proj.lightFrames.toMutableList()
                            updated[idx] = updated[idx].copy(userOverrideKeep = keep)
                            repo.saveProject(proj.copy(lightFrames = updated))
                            projects = repo.listProjects()
                            route = AppRoute.FrameInspector(proj.id)
                        },
                        onBack = { route = AppRoute.Home }
                    )
                } else {
                    route = AppRoute.Home
                }
            }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun FrameQualityInspectorScreen(
    project: StackProject,
    onToggleOverride: (Int, Boolean?) -> Unit,
    onBack: () -> Unit
) {
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Frame Quality (${project.acceptedCount}/${project.totalLightFrames} Kept)") },
                navigationIcon = {
                    IconButton(onClick = onBack) { Icon(Icons.Default.ArrowBack, contentDescription = "Back") }
                }
            )
        }
    ) { padding ->
        LazyColumn(
            modifier = Modifier.fillMaxSize().padding(padding),
            contentPadding = PaddingValues(14.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            itemsIndexed(project.lightFrames) { idx, frame ->
                val kept = frame.isAccepted(project.autoDiscardBadFrames)
                Card {
                    Row(
                        Modifier.fillMaxWidth().padding(12.dp),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column(Modifier.weight(1f)) {
                            Text(frame.displayName, fontWeight = FontWeight.Medium, fontSize = 13.sp)
                            Text(
                                if (frame.analyzed)
                                    "Score ${frame.qualityScore.toInt()} • ${frame.starCount} stars • FWHM ${String.format("%.1f", frame.medianFwhm)} • Trail ${String.format("%.2f", frame.medianEccentricity)} • ${frame.rejectReason.label}"
                                else "Pending analysis",
                                fontSize = 11.sp,
                                color = if (kept) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.error
                            )
                        }
                        Switch(
                            checked = kept,
                            onCheckedChange = { newKeep -> onToggleOverride(idx, newKeep) }
                        )
                    }
                }
            }
        }
    }
}
