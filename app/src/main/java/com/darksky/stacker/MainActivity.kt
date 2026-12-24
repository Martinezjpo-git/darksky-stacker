package com.darksky.stacker

import android.Manifest
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Bedtime
import androidx.compose.material.icons.filled.Explore
import androidx.compose.material.icons.filled.Layers
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.lifecycle.viewmodel.compose.viewModel
import com.darksky.stacker.service.StackingForegroundService
import com.darksky.stacker.ui.screens.*
import com.darksky.stacker.ui.theme.DarkSkyTheme

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val bars = SystemBarStyle.dark(Color.TRANSPARENT)
        enableEdgeToEdge(statusBarStyle = bars, navigationBarStyle = bars)
        setContent {
            val vm: AppViewModel = viewModel()
            DarkSkyTheme(redNightMode = vm.redNightMode) { DarkSkyApp(vm) }
        }
    }
}

@Composable
private fun DarkSkyApp(vm: AppViewModel) {
    val askForNotifications = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) {}
    val snackbar = remember { SnackbarHostState() }
    LaunchedEffect(vm.message) {
        vm.message?.let {
            snackbar.showSnackbar(it)
            vm.message = null
        }
    }

    BackHandler(enabled = vm.route != AppRoute.Home) { vm.back() }

    when (val route = vm.route) {
        AppRoute.Home -> Home(vm, snackbar)
        AppRoute.NewStack -> vm.draft?.let { draft ->
            NewStackScreen(
                draft = draft,
                busy = vm.pickingFiles,
                snackbar = snackbar,
                onChange = { vm.draft = it },
                onPickFolder = vm::addFolder,
                onPickFiles = vm::addFiles,
                onPickDarks = vm::addDarks,
                onClearDarks = vm::clearDarks,
                onPickFlats = vm::addFlats,
                onClearFlats = vm::clearFlats,
                onPaintMask = { vm.route = AppRoute.SkyMaskPainter },
                onStart = {
                    // Asked here, when there is about to be progress to show
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) askForNotifications.launch(Manifest.permission.POST_NOTIFICATIONS)
                    vm.startDraft()
                },
                onBack = vm::back
            )
        }
        AppRoute.SkyMaskPainter -> vm.draft?.let { draft ->
            SkyMaskPainterScreen(
                project = draft,
                repo = vm.repo,
                onSaved = {
                    vm.draft = draft.copy(hasCustomSkyMask = true)
                    vm.back()
                },
                onBack = vm::back
            )
        }
        is AppRoute.Editor -> vm.project(route.projectId)?.let { project ->
            EditorScreen(
                project = project,
                repo = vm.repo,
                snackbar = snackbar,
                work = vm.work,
                say = { vm.message = it },
                onProjectChanged = { edit -> vm.change(project.id, edit) },
                onBack = vm::back
            )
        }
        is AppRoute.Frames -> vm.project(route.projectId)?.let { project ->
            FramesScreen(
                project = project,
                running = StackingForegroundService.liveState.collectAsState().value.let { it.isRunning && it.activeProjectId == project.id },
                onSetOverride = { i, keep -> vm.setOverride(project.id, i, keep) },
                onRestack = { vm.restack(project.id) },
                onBack = vm::back
            )
        }
    }
}

private data class HomeTab(val title: String, val label: String, val icon: androidx.compose.ui.graphics.vector.ImageVector)

private val homeTabs = listOf(
    HomeTab("Stacks", "Stacks", Icons.Default.Layers),
    HomeTab("Tonight", "Tonight", Icons.Default.Bedtime),
    HomeTab("Sky map", "Sky map", Icons.Default.Explore)
)

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun Home(vm: AppViewModel, snackbar: SnackbarHostState) {
    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(homeTabs[vm.homeTab].title) },
                actions = {
                    IconButton(onClick = { vm.redNightMode = !vm.redNightMode }) {
                        Icon(
                            Icons.Default.Visibility,
                            contentDescription = if (vm.redNightMode) "Turn off red night vision" else "Turn on red night vision",
                            tint = if (vm.redNightMode) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
            )
        },
        bottomBar = {
            NavigationBar {
                homeTabs.forEachIndexed { i, tab ->
                    NavigationBarItem(
                        selected = vm.homeTab == i,
                        onClick = { vm.homeTab = i },
                        icon = { Icon(tab.icon, contentDescription = null) },
                        label = { Text(tab.label) }
                    )
                }
            }
        },
        snackbarHost = { SnackbarHost(snackbar) }
    ) { padding ->
        Box(Modifier.fillMaxSize().padding(padding)) {
            when (vm.homeTab) {
                0 -> ProjectsScreen(
                    projects = vm.projects,
                    repo = vm.repo,
                    onNewStack = vm::newStack,
                    onStart = { vm.start(it.id) },
                    onPause = { StackingForegroundService.requestPause() },
                    onOpenEditor = { vm.route = AppRoute.Editor(it.id) },
                    onOpenFrames = { vm.route = AppRoute.Frames(it.id) },
                    onRestack = { vm.restack(it.id) },
                    onDelete = { vm.delete(it.id) }
                )
                1 -> TonightScreen()
                else -> SkyMapScreen()
            }
        }
    }
}
