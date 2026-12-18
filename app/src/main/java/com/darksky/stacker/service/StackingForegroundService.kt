package com.darksky.stacker.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import androidx.core.app.NotificationCompat
import com.darksky.stacker.MainActivity
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.*
import com.darksky.stacker.nativeengine.NativeStackerEngine
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.util.concurrent.atomic.AtomicBoolean

data class ServiceLiveState(
    val activeProjectId: String? = null,
    val projectName: String = "",
    val status: ProjectStatus = ProjectStatus.DRAFT,
    val phaseLabel: String = "",
    val currentFrame: Int = 0,
    val totalFrames: Int = 0,
    val acceptedCount: Int = 0,
    val discardedCount: Int = 0,
    val lastStarsDetected: Int = 0,
    val lastFwhm: Float = 0f,
    val overallProgress: Float = 0f,
    val etaSeconds: Long = -1L,
    val thermalStatusLabel: String = "Normal",
    val isRunning: Boolean = false
)

class StackingForegroundService : Service() {

    companion object {
        const val CHANNEL_ID = "darksky_stacking_channel"
        const val NOTIFICATION_ID = 4201
        const val ACTION_START_OR_RESUME = "com.darksky.stacker.START_OR_RESUME"
        const val ACTION_PAUSE = "com.darksky.stacker.PAUSE"
        const val EXTRA_PROJECT_ID = "project_id"

        private val _liveState = MutableStateFlow(ServiceLiveState())
        val liveState: StateFlow<ServiceLiveState> = _liveState.asStateFlow()

        private val pauseRequested = AtomicBoolean(false)

        fun startOrResume(context: Context, projectId: String) {
            pauseRequested.set(false)
            val intent = Intent(context, StackingForegroundService::class.java).apply {
                action = ACTION_START_OR_RESUME
                putExtra(EXTRA_PROJECT_ID, projectId)
            }
            context.startForegroundService(intent)
        }

        fun requestPause(context: Context) {
            pauseRequested.set(true)
            val intent = Intent(context, StackingForegroundService::class.java).apply {
                action = ACTION_PAUSE
            }
            context.startService(intent)
        }
    }

    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private var workerJob: Job? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private lateinit var repo: ProjectRepository

    override fun onCreate() {
        super.onCreate()
        repo = ProjectRepository(applicationContext)
        createNotificationChannel()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_PAUSE -> {
                pauseRequested.set(true)
                updateNotification("Pausing after current frame...", _liveState.value.overallProgress, isPaused = true)
            }
            ACTION_START_OR_RESUME -> {
                val projectId = intent.getStringExtra(EXTRA_PROJECT_ID)
                if (projectId != null) {
                    pauseRequested.set(false)
                    startForegroundCompat(buildNotification("Starting DarkSky stack...", 0f, isPaused = false))
                    launchStackingJob(projectId)
                }
            }
        }
        return START_NOT_STICKY
    }

    private fun startForegroundCompat(notification: Notification) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun acquireWakeLock() {
        if (wakeLock == null) {
            val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "DarkSkyStacker::StackingWakeLock")
        }
        if (wakeLock?.isHeld == false) {
            wakeLock?.acquire(4 * 60 * 60 * 1000L) // up to 4 hours
        }
    }

    private fun releaseWakeLock() {
        if (wakeLock?.isHeld == true) {
            wakeLock?.release()
        }
    }

    private fun thermalLabel(): Pair<Int, String> {
        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        val status = pm.currentThermalStatus
        val label = when {
            status >= PowerManager.THERMAL_STATUS_CRITICAL -> "Hot (Cooling)"
            status >= PowerManager.THERMAL_STATUS_SEVERE -> "Warm (Throttling)"
            status >= PowerManager.THERMAL_STATUS_MODERATE -> "Warm"
            else -> "Cool"
        }
        return status to label
    }

    private fun launchStackingJob(projectId: String) {
        workerJob?.cancel()
        workerJob = serviceScope.launch {
            acquireWakeLock()
            try {
                runStackingPipeline(projectId)
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                val proj = repo.loadProject(projectId)
                if (proj != null) {
                    repo.saveProject(proj.copy(status = ProjectStatus.FAILED, lastError = e.message ?: "Stacking error"))
                }
                _liveState.value = _liveState.value.copy(status = ProjectStatus.FAILED, isRunning = false)
                updateNotification("Stack failed: ${e.message}", 0f, isPaused = true)
            } finally {
                releaseWakeLock()
            }
        }
    }

    private suspend fun checkThermalAndPace(project: StackProject, inPass2: Boolean): Boolean {
        val (tStatus, tLabel) = thermalLabel()
        if (tStatus >= PowerManager.THERMAL_STATUS_SEVERE) {
            NativeStackerEngine.flushCheckpoint(inPass2)
            repo.saveProject(project.copy(status = ProjectStatus.THERMAL_PAUSED))
            _liveState.value = _liveState.value.copy(
                status = ProjectStatus.THERMAL_PAUSED,
                thermalStatusLabel = tLabel,
                phaseLabel = "Phone warm — cooling 30s before resuming"
            )
            updateNotification("Cooling down for 30s (safe thermal pause)...", project.overallProgress(), isPaused = false)
            repeat(30) {
                if (pauseRequested.get()) return false
                delay(1000L)
            }
        }
        return !pauseRequested.get()
    }

    private suspend fun runStackingPipeline(projectId: String) {
        var project = repo.loadProject(projectId) ?: return
        if (project.lightFrames.isEmpty()) return

        val workDir = repo.getWorkDir(project.id).absolutePath
        val halfSize = project.resolutionMode.halfSize
        val refIdx = project.referenceIndex.coerceIn(0, project.lightFrames.lastIndex)
        val resumeExisting = project.width > 0 && project.height > 0 &&
            (project.pass1DoneCount > 0 || project.darksCompleted > 0 || project.sigmaPass2Started)

        // Probe dimensions from reference frame if new stack
        if (project.width <= 0 || project.height <= 0) {
            val refFrame = project.lightFrames[refIdx]
            val dims = NativeStackerEngine.probeFrameDimensions(
                applicationContext, Uri.parse(refFrame.uriString), refFrame.displayName, halfSize
            ) ?: throw IllegalStateException("Could not decode reference frame ${refFrame.displayName}")
            project = project.copy(width = dims.first, height = dims.second)
            repo.saveProject(project)
        }

        val okInit = NativeStackerEngine.initSession(
            workDir = workDir,
            width = project.width,
            height = project.height,
            mode = project.mode,
            useSigmaClip = project.useSigmaClip,
            resumeExisting = resumeExisting
        )
        if (!okInit) throw IllegalStateException("Failed to initialize native stacking session")

        // Apply custom sky mask if present
        if (project.mode == StackMode.FREEZE_GROUND && project.hasCustomSkyMask) {
            repo.loadSkyMaskUiGrid(project.id)?.let { (maskArr, mw, mh) ->
                NativeStackerEngine.setSkyMask(maskArr, mw, mh, project.skyMaskFeatherPx)
            }
        }

        val startTime = System.currentTimeMillis()
        var processedThisRun = 0
        val hwSummary = NativeStackerEngine.getHardwareSummary()
        val checkpointInterval = 8 // Flush in-RAM accumulators to disk every 8 frames (saves ~90% flash I/O)

        // --- PHASE 0: Master Dark Calibration (optional) ---
        if (project.darkFrames.isNotEmpty() && project.darksCompleted < project.darkFrames.size) {
            project = project.copy(status = ProjectStatus.STACKING_DARKS)
            repo.saveProject(project)
            for (i in project.darksCompleted until project.darkFrames.size) {
                if (pauseRequested.get() || !checkThermalAndPace(project, inPass2 = false)) {
                    pauseAndPersist(project, inPass2 = false)
                    return
                }
                val df = project.darkFrames[i]
                publishLive(project, "Calibrating dark ${i + 1}/${project.darkFrames.size} • $hwSummary", i + 1, project.darkFrames.size, 0, 0f, -1L)
                NativeStackerEngine.accumulateDarkFrame(applicationContext, Uri.parse(df.uriString), df.displayName, halfSize)
                project = project.copy(darksCompleted = i + 1)
                repo.saveProject(project)
            }
            NativeStackerEngine.finalizeMasterDark(project.darkFrames.size)
        }

        // --- PHASE 1: Reference Frame (single-pass zero-copy FD decode + accumulate if new) ---
        val mutableLights = project.lightFrames.toMutableList()
        run {
            val ref = mutableLights[refIdx]
            val needAccumRef = !ref.pass1Done
            publishLive(project, "Base frame (${ref.displayName}) • $hwSummary", 1, mutableLights.size, ref.starCount, ref.medianFwhm, -1L)
            val res = NativeStackerEngine.processFrameSinglePass(
                context = applicationContext,
                uri = Uri.parse(ref.uriString),
                displayName = ref.displayName,
                halfSize = halfSize,
                isReference = true,
                autoDiscard = false,
                userOverrideKeep = if (needAccumRef) true else false,
                isPass2 = false,
                alignmentModel = project.alignmentModel,
                sigmaKappa = project.sigmaKappa,
                thresholds = project.thresholds
            )
            mutableLights[refIdx] = ref.copy(
                analyzed = true,
                starCount = res.starCount,
                medianFwhm = res.medianFwhm,
                medianEccentricity = res.medianEccentricity,
                skyBackground = res.skyBackground,
                qualityScore = res.qualityScore,
                rejectReason = RejectReason.OK,
                inliers = res.inliers,
                homography = res.homography,
                pass1Done = true
            )
            project = project.copy(lightFrames = mutableLights.toList(), status = ProjectStatus.STACKING_PASS1)
            repo.saveProject(project)
        }

        // --- PHASE 2: Pass 1 (Single-Pass Zero-Copy Decode + Align + Quality Gate + GPU/NEON Accumulate) ---
        var framesSinceCheckpoint = 0
        for (i in mutableLights.indices) {
            if (mutableLights[i].pass1Done) continue
            if (pauseRequested.get() || !checkThermalAndPace(project, inPass2 = false)) {
                pauseAndPersist(project, inPass2 = false)
                return
            }

            val frame = mutableLights[i]
            val eta = estimateEta(startTime, ++processedThisRun, remainingUnits(project))
            publishLive(project, "Pass 1 • ${i + 1}/${mutableLights.size} • $hwSummary", i + 1, mutableLights.size, frame.starCount, frame.medianFwhm, eta)

            val res = NativeStackerEngine.processFrameSinglePass(
                context = applicationContext,
                uri = Uri.parse(frame.uriString),
                displayName = frame.displayName,
                halfSize = halfSize,
                isReference = false,
                autoDiscard = project.autoDiscardBadFrames,
                userOverrideKeep = frame.userOverrideKeep,
                isPass2 = false,
                alignmentModel = project.alignmentModel,
                sigmaKappa = project.sigmaKappa,
                thresholds = project.thresholds
            )

            mutableLights[i] = frame.copy(
                analyzed = true,
                starCount = res.starCount,
                medianFwhm = res.medianFwhm,
                medianEccentricity = res.medianEccentricity,
                skyBackground = res.skyBackground,
                qualityScore = res.qualityScore,
                rejectReason = res.rejectReason,
                inliers = res.inliers,
                homography = res.homography,
                pass1Done = true
            )
            project = project.copy(lightFrames = mutableLights.toList(), status = ProjectStatus.STACKING_PASS1)

            if (++framesSinceCheckpoint >= checkpointInterval) {
                NativeStackerEngine.flushCheckpoint(inPass2 = false)
                repo.saveProject(project)
                framesSinceCheckpoint = 0
            }
            publishLive(project, "Pass 1 • ${i + 1}/${mutableLights.size} • $hwSummary", i + 1, mutableLights.size, res.starCount, res.medianFwhm, eta)
        }
        NativeStackerEngine.flushCheckpoint(inPass2 = false)
        repo.saveProject(project)

        // --- PHASE 3: Optional Pass 2 (2-Pass Sigma Clipping on GPU/NEON) ---
        val doSigmaPass2 = project.useSigmaClip &&
            project.mode != StackMode.STAR_TRAILS &&
            project.acceptedCount >= 3

        if (doSigmaPass2) {
            if (!project.sigmaPass2Started) {
                NativeStackerEngine.beginSigmaPass2()
                project = project.copy(sigmaPass2Started = true, status = ProjectStatus.STACKING_PASS2)
                repo.saveProject(project)
            }

            framesSinceCheckpoint = 0
            for (i in mutableLights.indices) {
                val frame = mutableLights[i]
                if (frame.pass2Done) continue
                if (!frame.isAccepted(project.autoDiscardBadFrames)) {
                    mutableLights[i] = frame.copy(pass2Done = true)
                    continue
                }
                if (pauseRequested.get() || !checkThermalAndPace(project, inPass2 = true)) {
                    pauseAndPersist(project, inPass2 = true)
                    return
                }

                val eta = estimateEta(startTime, ++processedThisRun, remainingUnits(project))
                publishLive(project, "Pass 2 • Sigma-Clip ${i + 1}/${mutableLights.size} • $hwSummary", i + 1, mutableLights.size, frame.starCount, frame.medianFwhm, eta)

                NativeStackerEngine.processFrameSinglePass(
                    context = applicationContext,
                    uri = Uri.parse(frame.uriString),
                    displayName = frame.displayName,
                    halfSize = halfSize,
                    isReference = false,
                    autoDiscard = false,
                    userOverrideKeep = true,
                    isPass2 = true,
                    alignmentModel = project.alignmentModel,
                    sigmaKappa = project.sigmaKappa,
                    thresholds = project.thresholds,
                    homography = frame.homography
                )

                mutableLights[i] = frame.copy(pass2Done = true)
                project = project.copy(lightFrames = mutableLights.toList(), status = ProjectStatus.STACKING_PASS2)
                if (++framesSinceCheckpoint >= checkpointInterval) {
                    NativeStackerEngine.flushCheckpoint(inPass2 = true)
                    repo.saveProject(project)
                    framesSinceCheckpoint = 0
                }
            }
            NativeStackerEngine.flushCheckpoint(inPass2 = true)
            repo.saveProject(project)
        }

        // --- PHASE 4: Finalize Linear Stack & Auto-Analyze Astro Edit Dials ---
        publishLive(project, "Finalizing stack & auto-calibrating nebula stretch...", mutableLights.size, mutableLights.size, 0, 0f, 0L)
        val finalized = NativeStackerEngine.finalizeStack(usedSigmaPass2 = doSigmaPass2)
        if (!finalized) throw IllegalStateException("Failed to finalize stacked image")

        val autoParams = NativeStackerEngine.loadEditorProject(workDir, 1100) ?: AstroEditParams()
        project = project.copy(
            status = ProjectStatus.COMPLETED,
            editParams = autoParams,
            autoEditParams = autoParams,
            lastError = null
        )
        repo.saveProject(project)

        _liveState.value = ServiceLiveState(
            activeProjectId = project.id,
            projectName = project.name,
            status = ProjectStatus.COMPLETED,
            phaseLabel = "Stack complete! Open Dark Sky Studio to tweak & export.",
            currentFrame = project.totalLightFrames,
            totalFrames = project.totalLightFrames,
            acceptedCount = project.acceptedCount,
            discardedCount = project.discardedCount,
            overallProgress = 1f,
            etaSeconds = 0L,
            thermalStatusLabel = thermalLabel().second,
            isRunning = false
        )
        updateNotification("Stack Complete: ${project.name} (${project.acceptedCount} frames)", 1f, isPaused = true)
        stopForeground(STOP_FOREGROUND_DETACH)
        stopSelf()
    }

    private fun pauseAndPersist(project: StackProject, inPass2: Boolean) {
        NativeStackerEngine.flushCheckpoint(inPass2)
        val paused = project.copy(status = ProjectStatus.PAUSED)
        repo.saveProject(paused)
        _liveState.value = _liveState.value.copy(
            activeProjectId = paused.id,
            projectName = paused.name,
            status = ProjectStatus.PAUSED,
            phaseLabel = "Paused safely — resume anytime",
            overallProgress = paused.overallProgress(),
            isRunning = false
        )
        updateNotification("Paused (${(paused.overallProgress() * 100).toInt()}%) — tap to resume", paused.overallProgress(), isPaused = true)
        stopForeground(STOP_FOREGROUND_DETACH)
        stopSelf()
    }

    private fun remainingUnits(p: StackProject): Int {
        val hasP2 = p.useSigmaClip && p.mode != StackMode.STAR_TRAILS
        val total = p.darkFrames.size + p.lightFrames.size * (if (hasP2) 2 else 1)
        val done = p.darksCompleted + p.pass1DoneCount + (if (hasP2) p.pass2DoneCount else 0)
        return (total - done).coerceAtLeast(1)
    }

    private fun estimateEta(startMs: Long, doneThisRun: Int, remaining: Int): Long {
        if (doneThisRun <= 0) return -1L
        val elapsedSec = (System.currentTimeMillis() - startMs) / 1000.0
        val secPerUnit = elapsedSec / doneThisRun
        return (secPerUnit * remaining).toLong().coerceAtLeast(1L)
    }

    private fun publishLive(
        project: StackProject,
        phase: String,
        cur: Int,
        tot: Int,
        stars: Int,
        fwhm: Float,
        eta: Long
    ) {
        val (_, tLabel) = thermalLabel()
        val progress = project.overallProgress()
        _liveState.value = ServiceLiveState(
            activeProjectId = project.id,
            projectName = project.name,
            status = project.status,
            phaseLabel = phase,
            currentFrame = cur,
            totalFrames = tot,
            acceptedCount = project.acceptedCount,
            discardedCount = project.discardedCount,
            lastStarsDetected = stars,
            lastFwhm = fwhm,
            overallProgress = progress,
            etaSeconds = eta,
            thermalStatusLabel = tLabel,
            isRunning = true
        )
        val etaStr = if (eta > 0) " • ~${eta / 60}m ${eta % 60}s left" else ""
        updateNotification("$phase ($tLabel)$etaStr", progress, isPaused = false)
    }

    private fun createNotificationChannel() {
        val nm = getSystemService(NotificationManager::class.java)
        val ch = NotificationChannel(
            CHANNEL_ID,
            "DarkSky Background Stacking",
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = "Shows progress for background astrophotography stacks"
        }
        nm.createNotificationChannel(ch)
    }

    private fun buildNotification(text: String, progress: Float, isPaused: Boolean): Notification {
        val openIntent = PendingIntent.getActivity(
            this, 0,
            Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val builder = NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.ic_menu_camera)
            .setContentTitle(_liveState.value.projectName.ifEmpty { "DarkSky Stacker" })
            .setContentText(text)
            .setContentIntent(openIntent)
            .setOnlyAlertOnce(true)
            .setOngoing(!isPaused)
            .setProgress(100, (progress * 100).toInt().coerceIn(0, 100), false)

        if (!isPaused) {
            val pauseIntent = PendingIntent.getService(
                this, 1,
                Intent(this, StackingForegroundService::class.java).apply { action = ACTION_PAUSE },
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
            )
            builder.addAction(android.R.drawable.ic_media_pause, "Pause", pauseIntent)
        }
        return builder.build()
    }

    private fun updateNotification(text: String, progress: Float, isPaused: Boolean) {
        val nm = getSystemService(NotificationManager::class.java)
        nm.notify(NOTIFICATION_ID, buildNotification(text, progress, isPaused))
    }

    override fun onDestroy() {
        releaseWakeLock()
        serviceScope.cancel()
        super.onDestroy()
    }
}
