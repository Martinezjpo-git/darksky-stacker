package com.darksky.stacker

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.darksky.stacker.data.ProjectRepository
import com.darksky.stacker.model.FrameItem
import com.darksky.stacker.model.StackProject
import com.darksky.stacker.nativeengine.NativeStackerEngine
import com.darksky.stacker.service.StackingForegroundService
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

sealed interface AppRoute {
    data object Home : AppRoute
    data object NewStack : AppRoute
    data object SkyMaskPainter : AppRoute
    data class Editor(val projectId: String) : AppRoute
    data class Frames(val projectId: String) : AppRoute
}

/** App state that outlives rotation. All file access happens off the main thread. */
class AppViewModel(app: Application) : AndroidViewModel(app) {
    val repo = ProjectRepository(app)
    private val saver = Executors.newSingleThreadExecutor().asCoroutineDispatcher() // edits are saved in the order made

    var route by mutableStateOf<AppRoute>(AppRoute.Home)
    var homeTab by mutableIntStateOf(0)
    var redNightMode by mutableStateOf(false)
    var projects by mutableStateOf<List<StackProject>?>(null)
        private set
    var draft by mutableStateOf<StackProject?>(null)
    var pickingFiles by mutableStateOf(false)
        private set
    var message by mutableStateOf<String?>(null)

    /** For jobs that should finish even when their screen is left. */
    val work: CoroutineScope get() = viewModelScope

    init {
        viewModelScope.launch {
            StackingForegroundService.liveState
                .map { Triple(it.activeProjectId, it.status, it.isRunning) }
                .distinctUntilChanged()
                .collect { refresh() }
        }
    }

    override fun onCleared() = saver.close()

    fun refresh() {
        viewModelScope.launch { projects = withContext(saver) { repo.listProjects() } } // after any edit still being saved
    }

    fun project(id: String): StackProject? = projects?.firstOrNull { it.id == id }

    fun back() {
        route = when (route) {
            AppRoute.SkyMaskPainter -> AppRoute.NewStack
            else -> AppRoute.Home
        }
    }

    fun newStack() {
        if (draft == null) draft = StackProject(name = SimpleDateFormat("d MMM, HH:mm", Locale.getDefault()).format(Date()))
        route = AppRoute.NewStack
    }

    fun startDraft() {
        val p = draft ?: return
        val clean = p.copy(name = p.name.trim().ifEmpty { "Untitled stack" }, referenceIndex = p.lightFrames.size / 2)
        viewModelScope.launch {
            withContext(Dispatchers.IO) { repo.saveProject(clean) }
            draft = null
            route = AppRoute.Home
            refresh()
            start(clean.id)
        }
    }

    fun start(id: String) = StackingForegroundService.startOrResume(getApplication(), id)

    /** Stacks a finished project again, honouring frame choices made since. */
    fun restack(id: String) {
        viewModelScope.launch {
            withContext(Dispatchers.IO) { repo.update(id) { it.reset() } }
            refresh()
            route = AppRoute.Home
            start(id)
        }
    }

    fun delete(id: String) {
        viewModelScope.launch {
            withContext(Dispatchers.IO) { repo.deleteProject(id) }
            refresh()
        }
    }

    fun setOverride(id: String, index: Int, keep: Boolean?) = change(id) { p ->
        p.copy(lightFrames = p.lightFrames.toMutableList().also { it[index] = it[index].copy(userOverrideKeep = keep) })
    }

    fun change(id: String, edit: (StackProject) -> StackProject) {
        // The list in memory is what screens read, so it changes now and the file follows
        projects = projects?.map { if (it.id == id) edit(it).copy(updatedAtMs = System.currentTimeMillis()) else it }
        viewModelScope.launch(saver) { repo.update(id, edit) }
    }

    // --- Choosing photos ---

    fun addFolder(tree: Uri) = pick {
        persist(tree)
        val resolver = getApplication<Application>().contentResolver
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
        val columns = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME)
        // One query for the whole folder; asking per file takes seconds with a few hundred photos.
        val found = mutableListOf<FrameItem>()
        resolver.query(children, columns, null, null, null)?.use { c ->
            while (c.moveToNext()) {
                val name = c.getString(1) ?: continue
                found += FrameItem(DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0)).toString(), name)
            }
        }
        useLights(found)
    }

    fun addFiles(uris: List<Uri>) = pick { useLights(uris.map { describe(it) }) }

    fun addDarks(uris: List<Uri>) = pick {
        val darks = choosePhotos(uris.map { describe(it) }).map { it.copy(isDark = true) }
        withContext(Dispatchers.Main) { draft = draft?.copy(darkFrames = darks) }
    }

    fun clearDarks() { draft = draft?.copy(darkFrames = emptyList()) }

    fun addFlats(uris: List<Uri>) = pick {
        val flats = choosePhotos(uris.map { describe(it) }).map { it.copy(isDark = true) }
        withContext(Dispatchers.Main) { draft = draft?.copy(flatFrames = flats) }
    }

    fun clearFlats() { draft = draft?.copy(flatFrames = emptyList()) }

    private suspend fun useLights(found: List<FrameItem>) {
        val lights = choosePhotos(found)
        withContext(Dispatchers.Main) {
            if (lights.isEmpty()) message = "No RAW or JPEG photos found there."
            else draft = draft?.copy(lightFrames = lights, referenceIndex = lights.size / 2, hasCustomSkyMask = false)
        }
    }

    private fun pick(block: suspend () -> Unit) {
        viewModelScope.launch {
            pickingFiles = true
            try {
                withContext(Dispatchers.IO) { block() }
            } catch (e: Exception) {
                message = "Those files could not be opened."
            } finally {
                pickingFiles = false
            }
        }
    }

    private fun describe(uri: Uri): FrameItem {
        persist(uri)
        val name = getApplication<Application>().contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) else null }
        return FrameItem(uri.toString(), name ?: uri.lastPathSegment?.substringAfterLast('/') ?: "photo")
    }

    private fun persist(uri: Uri) {
        runCatching { getApplication<Application>().contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
    }
}

/**
 * Keeps photos of one kind, in shooting order. Cameras set to RAW+JPEG write every shot twice, and a stack
 * must not contain both.
 */
fun choosePhotos(found: List<FrameItem>): List<FrameItem> {
    val photos = found.filter { it.displayName.substringAfterLast('.', "").lowercase() in NativeStackerEngine.photoExtensions }
    val raws = photos.filter { NativeStackerEngine.isLikelyRaw(it.displayName) }
    val pool = raws.ifEmpty { photos }
    val main = pool.groupingBy { it.displayName.substringAfterLast('.').lowercase() }.eachCount().maxByOrNull { it.value }?.key
    return pool.filter { it.displayName.substringAfterLast('.').lowercase() == main }.sortedWith { a, b -> naturalCompare(a.displayName, b.displayName) }
}

/** "IMG_9" before "IMG_10". */
fun naturalCompare(a: String, b: String): Int {
    var i = 0
    var j = 0
    while (i < a.length && j < b.length) {
        if (a[i].isDigit() && b[j].isDigit()) {
            val si = i
            val sj = j
            while (i < a.length && a[i].isDigit()) i++
            while (j < b.length && b[j].isDigit()) j++
            val na = a.substring(si, i).trimStart('0')
            val nb = b.substring(sj, j).trimStart('0')
            if (na.length != nb.length) return na.length - nb.length
            val c = na.compareTo(nb)
            if (c != 0) return c
        } else {
            val c = a[i].lowercaseChar().compareTo(b[j].lowercaseChar())
            if (c != 0) return c
            i++
            j++
        }
    }
    return (a.length - i) - (b.length - j)
}
