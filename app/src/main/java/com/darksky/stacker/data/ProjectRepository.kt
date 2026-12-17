package com.darksky.stacker.data

import android.content.Context
import com.darksky.stacker.model.*
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

class ProjectRepository(private val context: Context) {

    private val projectsRoot: File
        get() = File(context.filesDir, "stack_projects").apply { mkdirs() }

    fun getWorkDir(projectId: String): File =
        File(projectsRoot, projectId).apply { mkdirs() }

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

    fun clearCheckpointBuffers(projectId: String): Long {
        val dir = getWorkDir(projectId)
        val names = listOf(
            "sky_sum.bin", "sky_sq.bin", "sky_w.bin",
            "gnd_sum.bin", "gnd_w.bin", "p1_mean.bin",
            "p1_std.bin", "sky_p2_sum.bin", "sky_p2_w.bin", "dark_sum.bin"
        )
        var freed = 0L
        for (n in names) {
            val f = File(dir, n)
            if (f.exists()) {
                freed += f.length()
                f.delete()
            }
        }
        return freed
    }

    fun listProjects(): List<StackProject> {
        val dirs = projectsRoot.listFiles()?.filter { it.isDirectory } ?: return emptyList()
        return dirs.mapNotNull { dir ->
            val f = File(dir, "project.json")
            if (f.exists()) runCatching { fromJson(JSONObject(f.readText())) }.getOrNull() else null
        }.sortedByDescending { it.updatedAtMs }
    }

    fun loadProject(projectId: String): StackProject? {
        val f = File(getWorkDir(projectId), "project.json")
        if (!f.exists()) return null
        return runCatching { fromJson(JSONObject(f.readText())) }.getOrNull()
    }

    fun saveProject(project: StackProject) {
        val updated = project.copy(updatedAtMs = System.currentTimeMillis())
        val dir = getWorkDir(updated.id)
        val tmp = File(dir, "project.json.tmp")
        val target = File(dir, "project.json")
        tmp.writeText(toJson(updated).toString(2))
        if (target.exists()) target.delete()
        tmp.renameTo(target)
    }

    fun deleteProject(projectId: String) {
        getWorkDir(projectId).deleteRecursively()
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
            put("keepTopPercent", p.thresholds.keepTopPercent)
        })
        put("lightFrames", JSONArray().apply { p.lightFrames.forEach { put(frameToJson(it)) } })
        put("darkFrames", JSONArray().apply { p.darkFrames.forEach { put(frameToJson(it)) } })
        put("darksCompleted", p.darksCompleted)
        put("referenceIndex", p.referenceIndex)
        put("status", p.status.name)
        put("sigmaPass2Started", p.sigmaPass2Started)
        put("width", p.width)
        put("height", p.height)
        put("lastError", p.lastError ?: JSONObject.NULL)
        put("editParams", floatArrayToJson(p.editParams.toFloatArray()))
        p.autoEditParams?.let { put("autoEditParams", floatArrayToJson(it.toFloatArray())) }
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
        put("H", JSONArray().apply { f.homography.forEach { put(it) } })
        put("p1", f.pass1Done)
        put("p2", f.pass2Done)
    }

    private fun floatArrayToJson(arr: FloatArray): JSONArray = JSONArray().apply {
        arr.forEach { put(it.toDouble()) }
    }

    private fun jsonToFloatArray(arr: JSONArray?): FloatArray {
        if (arr == null) return FloatArray(0)
        return FloatArray(arr.length()) { arr.optDouble(it, 0.0).toFloat() }
    }

    private fun frameFromJson(o: JSONObject): FrameItem {
        val hArr = o.optJSONArray("H")
        val h = if (hArr != null && hArr.length() == 9) {
            DoubleArray(9) { hArr.optDouble(it, if (it % 4 == 0) 1.0 else 0.0) }
        } else {
            doubleArrayOf(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
        }
        val ov = if (o.isNull("override")) null else o.optBoolean("override")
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
            rejectReason = RejectReason.fromCode(o.optInt("reject", 0)),
            inliers = o.optInt("inliers", 0),
            userOverrideKeep = ov,
            homography = h,
            pass1Done = o.optBoolean("p1", false),
            pass2Done = o.optBoolean("p2", false)
        )
    }

    private fun fromJson(o: JSONObject): StackProject {
        val th = o.optJSONObject("thresholds")
        val thresholds = if (th != null) {
            QualityThresholds(
                minStars = th.optInt("minStars", 12),
                maxFwhm = th.optDouble("maxFwhm", 7.5).toFloat(),
                maxEccentricity = th.optDouble("maxEccentricity", 0.58).toFloat(),
                maxSkyBackground = th.optDouble("maxSkyBackground", 0.35).toFloat(),
                starDetectSigma = th.optDouble("starDetectSigma", 5.0).toFloat(),
                keepTopPercent = th.optInt("keepTopPercent", 85)
            )
        } else QualityThresholds()

        val lightsJson = o.optJSONArray("lightFrames")
        val lights = if (lightsJson != null) List(lightsJson.length()) { frameFromJson(lightsJson.getJSONObject(it)) } else emptyList()
        val darksJson = o.optJSONArray("darkFrames")
        val darks = if (darksJson != null) List(darksJson.length()) { frameFromJson(darksJson.getJSONObject(it)) } else emptyList()

        val epArr = jsonToFloatArray(o.optJSONArray("editParams"))
        val aepArr = jsonToFloatArray(o.optJSONArray("autoEditParams"))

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
            qualityPreset = runCatching { QualityPreset.valueOf(o.optString("qualityPreset", "AUTO_BALANCED")) }.getOrDefault(QualityPreset.AUTO_BALANCED),
            thresholds = thresholds,
            lightFrames = lights,
            darkFrames = darks,
            darksCompleted = o.optInt("darksCompleted", 0),
            referenceIndex = o.optInt("referenceIndex", 0),
            status = runCatching { ProjectStatus.valueOf(o.optString("status", "DRAFT")) }.getOrDefault(ProjectStatus.DRAFT),
            sigmaPass2Started = o.optBoolean("sigmaPass2Started", false),
            width = o.optInt("width", 0),
            height = o.optInt("height", 0),
            lastError = if (o.isNull("lastError")) null else o.optString("lastError"),
            editParams = if (epArr.size >= 22) AstroEditParams.fromFloatArray(epArr) else AstroEditParams(),
            autoEditParams = if (aepArr.size >= 22) AstroEditParams.fromFloatArray(aepArr) else null
        )
    }
}
