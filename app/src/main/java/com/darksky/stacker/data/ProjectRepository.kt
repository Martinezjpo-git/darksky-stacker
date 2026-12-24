package com.darksky.stacker.data

import android.content.Context
import com.darksky.stacker.model.*
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

class ProjectRepository(private val context: Context) {

    private companion object {
        val WRITE_LOCK = Any() // shared by the activity's and the service's instances
    }

    private val projectsRoot: File
        get() = File(context.filesDir, "stack_projects").apply { mkdirs() }

    /** Ids become folder names, and one may come from a file or an intent: nothing but letters, digits and dashes. */
    fun getWorkDir(projectId: String): File {
        require(projectId.isNotEmpty() && projectId.length <= 64 && projectId.all { it.isLetterOrDigit() || it == '-' || it == '_' }) { "not a project id" }
        return File(projectsRoot, projectId).apply { mkdirs() }
    }

    fun hasStackedOutput(projectId: String): Boolean =
        File(getWorkDir(projectId), "stacked_linear.bin").exists()

    fun saveSkyMaskUiGrid(projectId: String, mask01: FloatArray, w: Int, h: Int) {
        val f = File(getWorkDir(projectId), "ui_sky_mask.bin")
        val bb = ByteBuffer.allocate(8 + mask01.size * 4).order(ByteOrder.LITTLE_ENDIAN)
        bb.putInt(w)
        bb.putInt(h)
        mask01.forEach { bb.putFloat(it) }
        f.writeBytes(bb.array())
    }

    fun loadSkyMaskUiGrid(projectId: String): Triple<FloatArray, Int, Int>? {
        val f = File(getWorkDir(projectId), "ui_sky_mask.bin")
        if (!f.exists()) return null
        val bytes = f.readBytes()
        if (bytes.size < 8) return null
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val w = bb.int
        val h = bb.int
        if (w <= 0 || h <= 0 || bytes.size < 8 + w * h * 4) return null
        val arr = FloatArray(w * h) { bb.float }
        return Triple(arr, w, h)
    }

    /** Decoded frames kept between pass 1 and pass 2. In the cache folder, so Android may reclaim it. */
    fun frameCacheDir(projectId: String): File = File(context.cacheDir, "frames/$projectId")

    private fun temporaryFiles(projectId: String): List<File> {
        val keep = setOf("project.json", "stacked_linear.bin", "sky_mask.map", "ui_sky_mask.bin", "cover.jpg")
        return getWorkDir(projectId).listFiles().orEmpty().filter { it.isFile && it.name !in keep } +
            frameCacheDir(projectId).listFiles().orEmpty()
    }

    fun temporaryBytes(projectId: String): Long = temporaryFiles(projectId).sumOf { it.length() }

    /** Deletes checkpoints and cached frames. Photos, settings and the finished stack stay. */
    fun clearTemporaryFiles(projectId: String): Long {
        var freed = 0L
        for (f in temporaryFiles(projectId)) {
            val size = f.length()
            if (f.delete()) freed += size
        }
        frameCacheDir(projectId).delete()
        return freed
    }

    fun coverFile(projectId: String): File = File(getWorkDir(projectId), "cover.jpg")

    fun listProjects(): List<StackProject> {
        val dirs = projectsRoot.listFiles()?.filter { it.isDirectory } ?: return emptyList()
        return dirs.mapNotNull { dir ->
            val f = File(dir, "project.json")
            if (f.exists()) runCatching { fromJson(JSONObject(f.readText())) }.getOrNull() else null
        }.sortedByDescending { it.createdAtMs }
    }

    fun loadProject(projectId: String): StackProject? {
        val f = File(getWorkDir(projectId), "project.json")
        if (!f.exists()) return null
        return runCatching { fromJson(JSONObject(f.readText())) }.getOrNull()
    }

    fun saveProject(project: StackProject) = synchronized(WRITE_LOCK) {
        val updated = project.copy(updatedAtMs = System.currentTimeMillis())
        val dir = getWorkDir(updated.id)
        val tmp = File(dir, "project.json.tmp")
        tmp.writeText(serialize(updated))
        // rename() replaces the old file in one step, so there is never a moment without a valid project
        tmp.renameTo(File(dir, "project.json"))
        Unit
    }

    /** Reads, changes and writes a project as one step, so the editor and the stacker cannot undo each other. */
    fun update(projectId: String, change: (StackProject) -> StackProject): StackProject? = synchronized(WRITE_LOCK) {
        loadProject(projectId)?.let(change)?.also { saveProject(it) }
    }

    fun serialize(project: StackProject): String = toJson(project).toString()
    fun deserialize(json: String): StackProject? = runCatching { fromJson(JSONObject(json)) }.getOrNull()

    fun deleteProject(projectId: String) {
        getWorkDir(projectId).deleteRecursively()
        frameCacheDir(projectId).deleteRecursively()
    }

    private fun toJson(p: StackProject): JSONObject = JSONObject().apply {
        put("id", p.id)
        put("name", p.name)
        put("createdAtMs", p.createdAtMs)
        put("updatedAtMs", p.updatedAtMs)
        put("mode", p.mode.name)
        put("resolutionMode", p.resolutionMode.name)
        put("useSigmaClip", p.useSigmaClip)
        put("sigmaKappa", p.sigmaKappa.toDouble())
        put("alignmentModel", p.alignmentModel.name)
        put("skyMaskFeatherPx", p.skyMaskFeatherPx.toDouble())
        put("hasCustomSkyMask", p.hasCustomSkyMask)
        put("autoDiscardBadFrames", p.autoDiscardBadFrames)
        put("qualityPreset", p.qualityPreset.name)
        put("thresholds", JSONObject().apply {
            put("minStars", p.thresholds.minStars)
            put("maxFwhm", p.thresholds.maxFwhm.toDouble())
            put("maxEccentricity", p.thresholds.maxEccentricity.toDouble())
            put("maxSkyBackground", p.thresholds.maxSkyBackground.toDouble())
            put("starDetectSigma", p.thresholds.starDetectSigma.toDouble())
        })
        put("lightFrames", JSONArray().apply { p.lightFrames.forEach { put(frameToJson(it)) } })
        put("darkFrames", JSONArray().apply { p.darkFrames.forEach { put(frameToJson(it)) } })
        put("darksCompleted", p.darksCompleted)
        put("flatFrames", JSONArray().apply { p.flatFrames.forEach { put(frameToJson(it)) } })
        put("flatsCompleted", p.flatsCompleted)
        put("referenceIndex", p.referenceIndex)
        put("autoReference", p.autoReference)
        put("engineVersion", p.engineVersion)
        put("status", p.status.name)
        put("sigmaPass2Started", p.sigmaPass2Started)
        put("width", p.width)
        put("height", p.height)
        put("lastError", p.lastError ?: JSONObject.NULL)
        put("editParams", EditJson.write(p.editParams))
        p.autoEditParams?.let { put("autoEditParams", EditJson.write(it)) }
    }

    private fun frameToJson(f: FrameItem): JSONObject = JSONObject().apply {
        put("uri", f.uriString)
        put("name", f.displayName)
        put("isDark", f.isDark)
        put("analyzed", f.analyzed)
        put("starCount", f.starCount)
        put("fwhm", f.medianFwhm.toDouble())
        put("ecc", f.medianEccentricity.toDouble())
        put("skyBg", f.skyBackground.toDouble())
        put("score", f.qualityScore.toDouble())
        put("reject", f.rejectReason.code)
        put("inliers", f.inliers)
        put("override", f.userOverrideKeep ?: JSONObject.NULL)
        if (f.pass1Done) put("T", JSONArray().apply { f.transform.forEach { put(it) } })
        put("p1", f.pass1Done)
        put("p2", f.pass2Done)
        put("stacked", f.stacked)
    }

    private fun frameFromJson(o: JSONObject): FrameItem {
        val saved = o.optJSONArray("T")
        val identity = IDENTITY_TRANSFORM
        val transform = if (saved != null && saved.length() == 12) DoubleArray(12) { saved.optDouble(it, identity[it]) } else identity
        val ov = if (o.isNull("override")) null else o.optBoolean("override")
        val done = o.optBoolean("p1", false)
        val reason = RejectReason.fromCode(o.optInt("reject", 0))
        return FrameItem(
            uriString = o.getString("uri"),
            displayName = o.optString("name", "frame"),
            isDark = o.optBoolean("isDark", false),
            analyzed = o.optBoolean("analyzed", false),
            starCount = o.optInt("starCount", 0),
            medianFwhm = o.optDouble("fwhm", 0.0).toFloat(),
            medianEccentricity = o.optDouble("ecc", 0.0).toFloat(),
            skyBackground = o.optDouble("skyBg", 0.0).toFloat(),
            qualityScore = o.optDouble("score", 0.0).toFloat(),
            rejectReason = reason,
            inliers = o.optInt("inliers", 0),
            userOverrideKeep = ov,
            transform = transform,
            pass1Done = done,
            pass2Done = o.optBoolean("p2", false),
            stacked = o.optBoolean("stacked", done && (ov ?: (reason == RejectReason.OK)))
        )
    }

    private fun fromJson(o: JSONObject): StackProject {
        val engine = o.optInt("engineVersion", 1)
        val preset = runCatching { QualityPreset.valueOf(o.optString("qualityPreset", "AUTO_BALANCED")) }.getOrDefault(QualityPreset.AUTO_BALANCED)
        val th = o.optJSONObject("thresholds")
        val defaults = QualityThresholds.forPreset(preset)
        // Version 1 measured star size differently, so its numbers cannot be carried over.
        val thresholds = if (th != null && engine >= 2) {
            QualityThresholds(
                minStars = th.optInt("minStars", defaults.minStars),
                maxFwhm = th.optDouble("maxFwhm", defaults.maxFwhm.toDouble()).toFloat(),
                maxEccentricity = th.optDouble("maxEccentricity", defaults.maxEccentricity.toDouble()).toFloat(),
                maxSkyBackground = th.optDouble("maxSkyBackground", defaults.maxSkyBackground.toDouble()).toFloat(),
                starDetectSigma = th.optDouble("starDetectSigma", defaults.starDetectSigma.toDouble()).toFloat()
            )
        } else defaults

        val lightsJson = o.optJSONArray("lightFrames")
        val lights = if (lightsJson != null) List(lightsJson.length()) { frameFromJson(lightsJson.getJSONObject(it)) } else emptyList()
        val darksJson = o.optJSONArray("darkFrames")
        val darks = if (darksJson != null) List(darksJson.length()) { frameFromJson(darksJson.getJSONObject(it)) } else emptyList()

        val flatsJson = o.optJSONArray("flatFrames")
        val flats = if (flatsJson != null) List(flatsJson.length()) { frameFromJson(flatsJson.getJSONObject(it)) } else emptyList()

        return StackProject(
            id = o.getString("id"),
            name = o.optString("name", "Untitled Stack"),
            createdAtMs = o.optLong("createdAtMs", System.currentTimeMillis()),
            updatedAtMs = o.optLong("updatedAtMs", System.currentTimeMillis()),
            mode = runCatching { StackMode.valueOf(o.getString("mode")) }.getOrDefault(StackMode.FREEZE_GROUND),
            resolutionMode = runCatching { ResolutionMode.valueOf(o.getString("resolutionMode")) }.getOrDefault(ResolutionMode.FAST_10MP),
            useSigmaClip = o.optBoolean("useSigmaClip", true),
            sigmaKappa = o.optDouble("sigmaKappa", 2.5).toFloat(),
            alignmentModel = runCatching { AlignmentModel.valueOf(o.getString("alignmentModel")) }.getOrDefault(AlignmentModel.HOMOGRAPHY),
            skyMaskFeatherPx = o.optDouble("skyMaskFeatherPx", 18.0).toFloat(),
            hasCustomSkyMask = o.optBoolean("hasCustomSkyMask", false),
            autoDiscardBadFrames = o.optBoolean("autoDiscardBadFrames", true),
            qualityPreset = preset,
            thresholds = thresholds,
            lightFrames = lights,
            darkFrames = darks,
            darksCompleted = o.optInt("darksCompleted", 0),
            flatFrames = flats,
            flatsCompleted = o.optInt("flatsCompleted", 0),
            referenceIndex = o.optInt("referenceIndex", 0),
            autoReference = o.optBoolean("autoReference", true),
            engineVersion = engine,
            status = runCatching { ProjectStatus.valueOf(o.optString("status", "DRAFT")) }.getOrDefault(ProjectStatus.DRAFT),
            sigmaPass2Started = o.optBoolean("sigmaPass2Started", false),
            width = o.optInt("width", 0),
            height = o.optInt("height", 0),
            lastError = if (o.isNull("lastError")) null else o.optString("lastError"),
            editParams = EditJson.read(o.opt("editParams")) ?: AstroEditParams(),
            autoEditParams = EditJson.read(o.opt("autoEditParams"))
        )
    }
}
