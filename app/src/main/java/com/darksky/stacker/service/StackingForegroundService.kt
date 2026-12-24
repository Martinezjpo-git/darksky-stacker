package com.darksky.stacker.service

import android.app.ActivityManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.net.Uri
import android.os.IBinder
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import androidx.core.app.NotificationCompat
import com.darksky.stacker.MainActivity
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.*
import com.darksky.stacker.nativeengine.FrameAnalysisResult
import com.darksky.stacker.nativeengine.NativeStackerEngine
import com.darksky.stacker.nativeengine.NativeStackerEngine.NO_FRAME
import com.darksky.stacker.nativeengine.SkyGrid
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.io.File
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
    val overallProgress: Float = 0f,
    val etaSeconds: Long = -1L,
    val thermalLabel: String = "Cool",
    val isRunning: Boolean = false,
    val pauseRequested: Boolean = false,
    val history: List<FrameItem> = emptyList() // measured frames so far, for the quality chart
)

/** A problem worth explaining to the person in plain words. */
private class StackException(message: String) : Exception(message)

class StackingForegroundService : Service() {

    companion object {
        private const val TAG = "StackingService"
        const val CHANNEL_ID = "darksky_stacking_channel"
        const val NOTIFICATION_ID = 4201
        const val ACTION_START_OR_RESUME = "com.darksky.stacker.START_OR_RESUME"
        const val ACTION_PAUSE = "com.darksky.stacker.PAUSE"
        const val EXTRA_PROJECT_ID = "project_id"

        private const val CHECKPOINT_EVERY_MS = 60_000L
        private const val LIVE_VIEW_EVERY_MS = 2_500L
        private const val MAX_FRAME_CACHE_BYTES = 12L * 1024 * 1024 * 1024

        private val _liveState = MutableStateFlow(ServiceLiveState())
        val liveState: StateFlow<ServiceLiveState> = _liveState.asStateFlow()

        // The stack so far, refreshed every few seconds while a screen is showing it
        private val _liveView = MutableStateFlow<Bitmap?>(null)
        val liveView: StateFlow<Bitmap?> = _liveView.asStateFlow()

        private val pauseRequested = AtomicBoolean(false)

        fun startOrResume(context: Context, projectId: String) {
            val intent = Intent(context, StackingForegroundService::class.java).apply {
                action = ACTION_START_OR_RESUME
                putExtra(EXTRA_PROJECT_ID, projectId)
            }
            context.startForegroundService(intent)
        }

        fun requestPause() {
            pauseRequested.set(true)
            _liveState.value = _liveState.value.copy(pauseRequested = true)
        }
    }

    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private var workerJob: Job? = null
    private var activeProjectId: String? = null
    private var lastStartId = 0
    private lateinit var repo: ProjectRepository
    private val powerManager by lazy { getSystemService(Context.POWER_SERVICE) as PowerManager }
    private val wakeLock by lazy {
        powerManager.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "DarkSkyStacker::StackingWakeLock").apply { setReferenceCounted(false) }
    }

    override fun onCreate() {
        super.onCreate()
        repo = ProjectRepository(applicationContext)
        createNotificationChannel()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        lastStartId = startId
        when (intent?.action) {
            ACTION_PAUSE -> {
                requestPause()
                if (workerJob?.isActive == true) notify("Pausing after this frame", _liveState.value.overallProgress, ongoing = true)
                else stopSelf(startId)
            }
            ACTION_START_OR_RESUME -> {
                val projectId = intent.getStringExtra(EXTRA_PROJECT_ID)
                startForeground(NOTIFICATION_ID, buildNotification("Getting ready", 0f, ongoing = true), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
                if (projectId == null) stopSelf(startId) else launchStack(projectId)
            }
            else -> if (workerJob?.isActive != true) stopSelf(startId)
        }
        return START_NOT_STICKY
    }

    /** Android 15 limits this kind of service to six hours a day. Pause cleanly instead of being killed. */
    override fun onTimeout(startId: Int, fgsType: Int) {
        requestPause()
        stopForeground(STOP_FOREGROUND_DETACH)
    }

    override fun onDestroy() {
        if (wakeLock.isHeld) wakeLock.release()
        serviceScope.cancel()
        super.onDestroy()
    }

    /** One stack at a time: starting another pauses the current one first, with its progress saved. */
    private fun launchStack(projectId: String) {
        val previous = workerJob?.takeIf { it.isActive }
        if (previous != null) {
            if (activeProjectId == projectId && !pauseRequested.get()) return
            requestPause()
        }
        activeProjectId = projectId
        workerJob = serviceScope.launch {
            val self = coroutineContext[Job]
            previous?.join()
            pauseRequested.set(false)
            try {
                runStack(projectId)
            } catch (e: CancellationException) {
                throw e
            } catch (e: StackException) {
                fail(projectId, e.message.orEmpty())
            } catch (e: OutOfMemoryError) {
                fail(projectId, "The phone ran out of memory. Close other apps, or stack this set at quarter size.")
            } catch (e: Exception) {
                Log.e(TAG, "Stack failed", e)
                fail(projectId, e.message ?: "Something went wrong while stacking.")
            } finally {
                NativeStackerEngine.closeSession()
                _liveView.value = null
                if (wakeLock.isHeld) wakeLock.release()
                withContext(NonCancellable + Dispatchers.Main) {
                    // onStartCommand also runs on this thread, so a newer stack has either replaced workerJob or not arrived
                    if (workerJob === self && stopSelfResult(lastStartId)) stopForeground(STOP_FOREGROUND_DETACH)
                }
            }
        }
    }

    private fun fail(projectId: String, message: String) {
        repo.update(projectId) { it.copy(status = ProjectStatus.FAILED, lastError = message) }
        _liveState.value = _liveState.value.copy(status = ProjectStatus.FAILED, phaseLabel = message, isRunning = false)
        notify(message, _liveState.value.overallProgress, ongoing = false)
    }

    // --- The pipeline ---

    private suspend fun runStack(projectId: String) {
        val loaded = repo.loadProject(projectId) ?: return
        if (loaded.lightFrames.isEmpty()) return
        val workDir = repo.getWorkDir(projectId).absolutePath
        val halfSize = loaded.resolutionMode.halfSize
        NativeStackerEngine.closeSession()

        val restored = if (loaded.hasProgress) restoreProgress(loaded, workDir) else null
        val run = StackRun(restored ?: loaded.reset())
        if (restored == null) startClean(run.project)
        run.publish("Choosing the sharpest base frame")
        if (restored == null && run.project.autoReference) run.project = run.project.copy(referenceIndex = pickReference(run.project))

        val refIndex = run.project.referenceIndex.coerceIn(0, run.project.lightFrames.lastIndex)
        val refItem = run.project.lightFrames[refIndex]
        run.publish("Reading the base frame")
        val reference = decode(refItem, halfSize)
        if (reference == NO_FRAME) throw StackException("The base frame ${refItem.displayName} could not be read. Check that the photos are still where they were.")
        try {
            val (w, h) = NativeStackerEngine.frameSize(reference)
            checkMemory(w, h, run.project)
            var resume = restored != null
            if (!NativeStackerEngine.initSession(workDir, reference, run.project.mode, run.project.useSigmaClip, resume)) {
                // The saved progress is damaged or belongs to other settings: start this stack again.
                if (!resume) throw StackException("There was not enough memory to start. Try quarter size.")
                resume = false
                run.project = loaded.reset().copy(referenceIndex = refIndex)
                startClean(run.project)
                if (!NativeStackerEngine.initSession(workDir, reference, run.project.mode, run.project.useSigmaClip, false)) throw StackException("The stack could not be started.")
            }
            run.project = run.project.copy(width = w, height = h)
            if (run.project.mode == StackMode.FREEZE_GROUND) applySkyMask(run, reference)
            if (!readCalibration(run, workDir, halfSize)) return pause(run, checkpoint = false)

            NativeStackerEngine.setReference(reference, run.project.thresholds, freshStack = !resume)
            if (!run.project.lightFrames[refIndex].pass1Done) {
                val r = NativeStackerEngine.stackFrame(reference, isReference = true, autoDiscard = false, userOverrideKeep = true, alignment = run.project.alignmentModel)
                if (!r.stacked) throw StackException("The base frame ${refItem.displayName} could not be stacked.")
                run.record(refIndex, r)
                run.cacheFrame(refIndex, reference)
            }
        } finally {
            NativeStackerEngine.freeFrame(reference)
        }

        run.project = run.project.copy(status = ProjectStatus.STACKING_PASS1)
        run.persist()
        run.startPhase()

        val lights = run.project.lightFrames.indices.filter { !run.project.lightFrames[it].pass1Done }
        val finished = forEachDecoded(lights, run, { decode(run.project.lightFrames[it], halfSize, thresholds = run.project.thresholds) }) { i, frame ->
            val item = run.project.lightFrames[i]
            val r = NativeStackerEngine.stackFrame(frame, false, run.project.autoDiscardBadFrames, item.userOverrideKeep, run.project.alignmentModel)
            run.record(i, r)
            if (r.stacked) run.cacheFrame(i, frame)
            run.frameDone("Stacking ${run.project.pass1DoneCount} of ${run.project.totalLightFrames}")
        }
        if (!finished) return pause(run)

        if (run.project.usesPass2 && run.project.acceptedCount >= 3) {
            if (!run.project.sigmaPass2Started) {
                // Saved before the sums are converted for pass 2, so a kill at any later point resumes from here
                run.project = run.project.copy(sigmaPass2Started = true, status = ProjectStatus.STACKING_PASS2)
                run.checkpoint()
            }
            if (!NativeStackerEngine.beginPass2()) throw StackException("The second pass could not be started.")
            run.startPhase()
            val again = run.project.lightFrames.indices.filter { run.project.lightFrames[it].stacked && !run.project.lightFrames[it].pass2Done }
            val done = forEachDecoded(again, run, { run.loadCached(it).takeIf { h -> h != NO_FRAME } ?: decode(run.project.lightFrames[it], halfSize) }) { i, frame ->
                NativeStackerEngine.stackFramePass2(frame, run.project.lightFrames[i].transform, run.project.sigmaKappa)
                run.update(i) { it.copy(pass2Done = true) }
                run.dropCached(i)
                run.frameDone("Removing satellites, ${run.project.pass2DoneCount} of ${run.project.acceptedCount}")
            }
            if (!done) return pause(run)
        }

        run.publish("Saving the stack")
        if (!NativeStackerEngine.finalizeStack()) throw StackException("The finished stack could not be saved. Free some storage and try again.")
        NativeStackerEngine.liveView(1080)?.let { cover ->
            repo.coverFile(projectId).outputStream().use { cover.compress(Bitmap.CompressFormat.JPEG, 88, it) }
        }
        run.project = run.project.copy(status = ProjectStatus.COMPLETED, autoEditParams = null, lastError = run.notice)
        run.persist()
        repo.clearTemporaryFiles(projectId)
        _liveState.value = run.liveState("Finished", running = false).copy(overallProgress = 1f, etaSeconds = 0)
        notify("Finished: ${run.project.acceptedCount} of ${run.project.totalLightFrames} frames stacked", 1f, ongoing = false)
    }

    /** Progress as of the last checkpoint, combined with the current settings, or null if there is none to use. */
    private fun restoreProgress(current: StackProject, workDir: String): StackProject? {
        val saved = NativeStackerEngine.readCheckpointState(workDir)?.let(repo::deserialize) ?: return null
        if (saved.engineVersion != ENGINE_VERSION || saved.lightFrames.map { it.uriString } != current.lightFrames.map { it.uriString }) return null
        return saved.copy(
            name = current.name,
            lightFrames = saved.lightFrames.mapIndexed { i, f -> f.copy(userOverrideKeep = current.lightFrames[i].userOverrideKeep) }
        )
    }

    private fun startClean(project: StackProject) {
        repo.clearTemporaryFiles(project.id)
        File(repo.getWorkDir(project.id), "sky_mask.map").delete()
    }

    /** Scores a handful of frames around the middle of the sequence and picks the best as the base. */
    private suspend fun pickReference(project: StackProject): Int = coroutineScope {
        val n = project.lightFrames.size
        val middle = n / 2
        if (n < 4) return@coroutineScope middle
        val candidates = listOf(0.30, 0.42, 0.50, 0.58, 0.70).map { (it * n).toInt().coerceIn(0, n - 1) }.distinct()
            .filter { project.lightFrames[it].userOverrideKeep != false }
        var best = middle
        var bestScore = -1f
        for (pair in candidates.chunked(2)) {
            val scores = pair.map { i ->
                async(Dispatchers.IO) {
                    val h = decode(project.lightFrames[i], halfSize = true, thresholds = project.thresholds)
                    if (h == NO_FRAME) return@async i to -1f
                    try {
                        val (score, verdict) = NativeStackerEngine.frameQuality(h)
                        i to if (verdict == RejectReason.OK) score + 100f else score
                    } finally {
                        NativeStackerEngine.freeFrame(h)
                    }
                }
            }.awaitAll()
            for ((i, score) in scores) if (score > bestScore) { bestScore = score; best = i }
        }
        best
    }

    private fun applySkyMask(run: StackRun, reference: Long) {
        val painted = if (run.project.hasCustomSkyMask) repo.loadSkyMaskUiGrid(run.project.id)?.let { SkyGrid(it.first, it.second, it.third) } else null
        val grid = painted ?: NativeStackerEngine.detectSkyMask(reference)
        if (grid != null) NativeStackerEngine.setSkyMask(grid, run.project.skyMaskFeatherPx)
        else run.notice = "No clear horizon was found, so the whole frame was aligned as sky. Paint a mask and restack if there is a foreground."
    }

    /** Averages the dark frames, then the flat frames. Returns false when paused halfway. */
    private suspend fun readCalibration(run: StackRun, workDir: String, halfSize: Boolean): Boolean {
        suspend fun read(frames: List<FrameItem>, master: String, kind: String, count: (Int) -> Unit, finish: () -> Boolean, unusable: String): Boolean {
            if (frames.isEmpty() || File(workDir, master).exists()) return true
            run.project = run.project.copy(status = ProjectStatus.STACKING_DARKS)
            run.startPhase()
            var used = 0
            val finished = forEachDecoded(frames.indices.toList(), run, { decode(frames[it], halfSize, isDark = true) }) { i, frame ->
                if (frame != NO_FRAME && NativeStackerEngine.addCalibration(frame)) used++
                count(i + 1)
                run.frameDone("Reading $kind ${i + 1} of ${frames.size}", canCheckpoint = false)
            }
            if (!finished) return false
            if (used == 0) run.notice = "The $kind frames could not be used: they must be the same size as the photos."
            else if (!finish()) run.notice = unusable
            return true
        }
        return read(run.project.darkFrames, "master_dark.bin", "dark", { run.project = run.project.copy(darksCompleted = it) }, NativeStackerEngine::finalizeMasterDark, "The dark frames could not be saved.") &&
            read(run.project.flatFrames, "master_flat.bin", "flat", { run.project = run.project.copy(flatsCompleted = it) }, NativeStackerEngine::finalizeMasterFlat, "The flat frames were too dark or too bright to use, so they were left out.")
    }

    private fun decode(item: FrameItem, halfSize: Boolean, isDark: Boolean = false, thresholds: QualityThresholds = QualityThresholds()): Long =
        NativeStackerEngine.decodeFrame(applicationContext, Uri.parse(item.uriString), item.displayName, halfSize, isDark, thresholds)

    /**
     * Decodes several frames ahead while earlier ones are being stacked, and hands them over in order.
     * Returns false if a pause was requested. Every decoded frame is freed, whatever happens.
     */
    private suspend fun forEachDecoded(indices: List<Int>, run: StackRun, decode: (Int) -> Long, use: suspend (Int, Long) -> Unit): Boolean {
        val pending = ArrayDeque<Pair<Int, Deferred<Long>>>()
        val queue = indices.iterator()
        try {
            while (true) {
                if (!waitUntilCool(run)) return false
                val ahead = decodeAhead(run.project)
                while (pending.size < ahead && queue.hasNext()) {
                    val i = queue.next()
                    // Not cancellable: a native decode cannot stop midway, and its result must reach freeFrame
                    pending.addLast(i to serviceScope.async(Dispatchers.IO + NonCancellable) { decode(i) })
                }
                val (index, job) = pending.removeFirstOrNull() ?: return true
                val frame = job.await()
                try {
                    if (pauseRequested.get()) return false
                    use(index, frame)
                } finally {
                    NativeStackerEngine.freeFrame(frame)
                }
            }
        } finally {
            withContext(NonCancellable) {
                for ((_, job) in pending) runCatching { NativeStackerEngine.freeFrame(job.await()) }
            }
        }
    }

    /** How many frames to decode at once: more is faster, until heat or memory says otherwise. */
    private fun decodeAhead(project: StackProject): Int {
        if (powerManager.currentThermalStatus >= PowerManager.THERMAL_STATUS_MODERATE) return 1
        val wanted = if (project.resolutionMode.halfSize) 3 else 2
        val perFrame = project.width.toLong() * project.height * 6 * 5 / 3 // the frame plus the decoder's own buffers
        if (perFrame <= 0) return wanted
        return (availableMemory() / perFrame).coerceIn(1, wanted.toLong()).toInt()
    }

    private fun memoryInfo() = ActivityManager.MemoryInfo().also { (getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager).getMemoryInfo(it) }
    private fun availableMemory(): Long = memoryInfo().let { it.availMem - it.threshold }

    private fun checkMemory(w: Int, h: Int, project: StackProject) {
        val need = estimateStackCost(w, h, project.mode, project.useSigmaClip).memoryBytes
        val total = memoryInfo().totalMem
        if (need > total * 0.7) {
            throw StackException("This stack needs about ${"%.1f".format(need / 1e9)} GB of memory and the phone has ${"%.0f".format(total / 1e9)} GB. Use quarter size.")
        }
    }

    /** Holds the work while the phone is hot. Returns false if a pause was requested. */
    private suspend fun waitUntilCool(run: StackRun): Boolean {
        if (pauseRequested.get()) return false
        if (powerManager.currentThermalStatus < PowerManager.THERMAL_STATUS_SEVERE) return true
        val before = run.project.status
        if (run.project.pass1DoneCount > 0) run.checkpoint()
        run.project = run.project.copy(status = ProjectStatus.THERMAL_PAUSED)
        while (powerManager.currentThermalStatus >= PowerManager.THERMAL_STATUS_SEVERE) {
            run.publish("The phone is hot. Waiting for it to cool down")
            repeat(10) {
                if (pauseRequested.get()) {
                    run.project = run.project.copy(status = before)
                    return false
                }
                delay(1000)
            }
        }
        run.project = run.project.copy(status = before)
        run.startPhase()
        return true
    }

    private fun pause(run: StackRun, checkpoint: Boolean = true) {
        run.project = run.project.copy(status = ProjectStatus.PAUSED)
        if (checkpoint) run.checkpoint() else run.persist()
        _liveState.value = run.liveState("Paused", running = false)
        notify("Paused at ${(run.project.overallProgress() * 100).toInt()}%", run.project.overallProgress(), ongoing = false)
    }

    /** The project being stacked, with everything that has to happen when a frame is done. */
    private inner class StackRun(var project: StackProject) {
        var notice: String? = null
        private var lastCheckpoint = SystemClock.elapsedRealtime()
        private var lastLiveView = 0L
        private var lastNotification = 0L
        private var lastFrame = SystemClock.elapsedRealtime()
        private var secondsPerFrame = 0.0
        private var cacheBudget = -1L
        private val cacheDir = repo.frameCacheDir(project.id)

        fun startPhase() {
            lastFrame = SystemClock.elapsedRealtime()
            secondsPerFrame = 0.0
        }

        fun update(i: Int, change: (FrameItem) -> FrameItem) {
            project = project.copy(lightFrames = project.lightFrames.toMutableList().also { it[i] = change(it[i]) })
        }

        fun record(i: Int, r: FrameAnalysisResult) = update(i) {
            it.copy(
                analyzed = true, starCount = r.starCount, medianFwhm = r.medianFwhm, medianEccentricity = r.medianEccentricity,
                skyBackground = r.skyBackground, qualityScore = r.qualityScore, rejectReason = r.rejectReason, inliers = r.inliers,
                transform = r.transform, stacked = r.stacked, pass1Done = true
            )
        }

        fun frameDone(label: String, canCheckpoint: Boolean = true) {
            val now = SystemClock.elapsedRealtime()
            val took = (now - lastFrame) / 1000.0
            secondsPerFrame = if (secondsPerFrame == 0.0) took else secondsPerFrame * 0.85 + took * 0.15
            lastFrame = now
            if (canCheckpoint && now - lastCheckpoint > CHECKPOINT_EVERY_MS) checkpoint()
            if (canCheckpoint && now - lastLiveView > LIVE_VIEW_EVERY_MS && _liveView.subscriptionCount.value > 0) {
                lastLiveView = now
                NativeStackerEngine.liveView(900)?.let { _liveView.value = it }
            }
            publish(label)
        }

        fun checkpoint() {
            persist()
            if (!NativeStackerEngine.writeCheckpoint(repo.serialize(project))) Log.w(TAG, "Checkpoint failed; continuing with the previous one")
            lastCheckpoint = SystemClock.elapsedRealtime()
            lastFrame = lastCheckpoint
        }

        /** Saves for the project list. Keeps the name and frame choices the person may have changed meanwhile. */
        fun persist() {
            repo.update(project.id) { stored ->
                project = project.copy(
                    name = stored.name,
                    lightFrames = project.lightFrames.mapIndexed { i, f -> f.copy(userOverrideKeep = stored.lightFrames.getOrNull(i)?.userOverrideKeep) }
                )
                project
            }
        }

        // Pass 2 needs every frame again. Reading a decoded frame back is much faster than decoding the RAW
        // file twice, so frames are kept while there is storage to spare.
        fun cacheFrame(i: Int, frame: Long) {
            if (!project.usesPass2) return
            val bytes = project.width.toLong() * project.height * 6
            if (cacheBudget < 0) {
                cacheDir.mkdirs()
                cacheBudget = minOf(MAX_FRAME_CACHE_BYTES, cacheDir.usableSpace / 4)
            }
            if (cacheBudget < bytes) return
            if (NativeStackerEngine.saveFrameCache(frame, cacheFile(i).path)) cacheBudget -= bytes
        }

        fun loadCached(i: Int): Long = cacheFile(i).let { if (it.exists()) NativeStackerEngine.loadFrameCache(it.path) else NO_FRAME }
        fun dropCached(i: Int) { cacheFile(i).delete() }
        private fun cacheFile(i: Int) = File(cacheDir, "$i.frm")

        fun publish(label: String) {
            wakeLock.acquire(20 * 60_000L) // renewed with every frame, so it can never be left on for long
            val state = liveState(label, running = true)
            _liveState.value = state
            val now = SystemClock.elapsedRealtime()
            if (now - lastNotification > 1000) {
                lastNotification = now
                notify(label + if (state.etaSeconds > 0) ", about ${formatDuration(state.etaSeconds)} left" else "", state.overallProgress, ongoing = true)
            }
        }

        fun liveState(label: String, running: Boolean) = ServiceLiveState(
            activeProjectId = project.id,
            projectName = project.name,
            status = project.status,
            phaseLabel = label,
            currentFrame = if (project.sigmaPass2Started) project.pass2DoneCount else project.pass1DoneCount,
            totalFrames = project.totalLightFrames,
            acceptedCount = project.acceptedCount,
            discardedCount = project.discardedCount,
            overallProgress = progress(),
            etaSeconds = eta(),
            thermalLabel = thermalLabel(),
            isRunning = running,
            pauseRequested = running && pauseRequested.get(),
            history = project.lightFrames.filter { it.pass1Done }
        )

        private fun progress(): Float {
            if (!project.sigmaPass2Started) return project.overallProgress()
            val second = project.pass2DoneCount.toFloat() / project.acceptedCount.coerceAtLeast(1)
            return (0.5f + 0.5f * second).coerceIn(0f, 1f)
        }

        private fun eta(): Long {
            if (secondsPerFrame == 0.0) return -1
            val first = project.totalLightFrames - project.pass1DoneCount
            val seconds = if (project.sigmaPass2Started) (project.acceptedCount - project.pass2DoneCount) * secondsPerFrame
            else first * secondsPerFrame + if (project.usesPass2) (project.acceptedCount + first) * secondsPerFrame * 0.5 else 0.0
            return seconds.toLong().coerceAtLeast(1)
        }
    }

    private fun thermalLabel(): String = when (powerManager.currentThermalStatus) {
        PowerManager.THERMAL_STATUS_NONE -> "Cool"
        PowerManager.THERMAL_STATUS_LIGHT -> "Mild"
        PowerManager.THERMAL_STATUS_MODERATE -> "Warm"
        else -> "Hot"
    }

    // --- Notification ---

    private fun createNotificationChannel() {
        val channel = NotificationChannel(CHANNEL_ID, "Stacking progress", NotificationManager.IMPORTANCE_LOW).apply {
            description = "Shows progress while a stack runs in the background"
        }
        getSystemService(NotificationManager::class.java).createNotificationChannel(channel)
    }

    private fun buildNotification(text: String, progress: Float, ongoing: Boolean): Notification {
        val open = PendingIntent.getActivity(
            this, 0,
            Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val builder = NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.ic_menu_camera)
            .setContentTitle(_liveState.value.projectName.ifEmpty { "DarkSky Stacker" })
            .setContentText(text)
            .setContentIntent(open)
            .setOnlyAlertOnce(true)
            .setOngoing(ongoing)
        if (ongoing) {
            builder.setProgress(100, (progress * 100).toInt().coerceIn(0, 100), progress <= 0f)
            val pause = PendingIntent.getService(
                this, 1,
                Intent(this, StackingForegroundService::class.java).apply { action = ACTION_PAUSE },
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
            )
            builder.addAction(android.R.drawable.ic_media_pause, "Pause", pause)
        }
        return builder.build()
    }

    private fun notify(text: String, progress: Float, ongoing: Boolean) {
        getSystemService(NotificationManager::class.java).notify(NOTIFICATION_ID, buildNotification(text, progress, ongoing))
    }
}

fun formatDuration(seconds: Long): String = when {
    seconds < 60 -> "$seconds s"
    seconds < 3600 -> "${(seconds + 30) / 60} min"
    else -> "${seconds / 3600} h ${(seconds % 3600) / 60} min"
}
