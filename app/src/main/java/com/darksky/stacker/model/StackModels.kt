package com.darksky.stacker.model

import java.util.UUID

enum class StackMode(val nativeValue: Int, val label: String, val subtitle: String) {
    FREEZE_GROUND(0, "Milky Way + landscape", "Aligns the stars and keeps the foreground sharp"),
    SKY_ONLY(1, "Sky only", "Aligns the whole frame, for telephoto and deep sky"),
    STAR_TRAILS(2, "Star trails", "Keeps the brightest value of every frame")
}

enum class ResolutionMode(val halfSize: Boolean, val label: String, val subtitle: String) {
    FAST_10MP(true, "Quarter size", "2×2 binning: faster, cleaner, a quarter of the memory"),
    FULL_42MP(false, "Full size", "Every sensor pixel, for large prints and deep crops")
}

enum class AlignmentModel(val nativeValue: Int, val label: String) {
    HOMOGRAPHY(0, "Projective (Wide-Angle)"),
    AFFINE(1, "Affine (Telephoto)")
}

enum class RejectReason(val code: Int, val label: String) {
    OK(0, "Good"),
    TOO_FEW_STARS(1, "Too few stars"),
    BLURRY(2, "Soft or out of focus"),
    TRAILED(3, "Stars trailed"),
    CLOUDY_OR_BRIGHT(4, "Cloud or bright sky"),
    DECODE_ERROR(5, "Could not be read"),
    ALIGN_FAILED(6, "Could not be aligned");

    companion object {
        fun fromCode(code: Int): RejectReason = entries.firstOrNull { it.code == code } ?: OK
    }
}

enum class QualityPreset(val label: String) {
    AUTO_BALANCED("Balanced"),
    STRICT("Strict"),
    LENIENT("Lenient"),
    KEEP_ALL("Keep all"),
    CUSTOM("Custom")
}

/** Star size is in pixels of a frame 4000 px wide, so one setting suits both quarter and full size. */
data class QualityThresholds(
    val minStars: Int = 12,
    val maxFwhm: Float = 4.5f,
    val maxEccentricity: Float = 0.70f,
    val maxSkyBackground: Float = 0.35f,
    val starDetectSigma: Float = 5.0f
) {
    fun toNativeArray(): FloatArray = floatArrayOf(
        minStars.toFloat(),
        maxFwhm,
        maxEccentricity,
        maxSkyBackground,
        starDetectSigma
    )

    companion object {
        fun forPreset(preset: QualityPreset): QualityThresholds = when (preset) {
            QualityPreset.STRICT -> QualityThresholds(minStars = 25, maxFwhm = 3.2f, maxEccentricity = 0.55f, maxSkyBackground = 0.25f)
            QualityPreset.LENIENT -> QualityThresholds(minStars = 8, maxFwhm = 7.0f, maxEccentricity = 0.85f, maxSkyBackground = 0.50f)
            QualityPreset.KEEP_ALL -> QualityThresholds(minStars = 4, maxFwhm = 40.0f, maxEccentricity = 1.0f, maxSkyBackground = 0.99f)
            QualityPreset.AUTO_BALANCED, QualityPreset.CUSTOM -> QualityThresholds()
        }
    }
}

/** 3x3 alignment to the reference frame, then the frame's own sky level (r, g, b). */
val IDENTITY_TRANSFORM: DoubleArray get() = doubleArrayOf(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0)

data class FrameItem(
    val uriString: String,
    val displayName: String,
    val isDark: Boolean = false,
    val analyzed: Boolean = false,
    val starCount: Int = 0,
    val medianFwhm: Float = 0f,
    val medianEccentricity: Float = 0f,
    val skyBackground: Float = 0f,
    val qualityScore: Float = 0f,
    val rejectReason: RejectReason = RejectReason.OK,
    val inliers: Int = 0,
    // null = follow automatic decision; true = force keep; false = force discard
    val userOverrideKeep: Boolean? = null,
    val transform: DoubleArray = IDENTITY_TRANSFORM,
    val pass1Done: Boolean = false,
    val pass2Done: Boolean = false,
    // Whether the frame actually went into the stack, which a later change of override does not alter
    val stacked: Boolean = false
) {
    fun isAccepted(autoDiscard: Boolean): Boolean {
        userOverrideKeep?.let { return it }
        if (!autoDiscard) return rejectReason != RejectReason.DECODE_ERROR && rejectReason != RejectReason.ALIGN_FAILED
        return rejectReason == RejectReason.OK
    }

    /** The same photo with everything a stack run recorded wiped, but the user's keep/discard choice kept. */
    fun withoutProgress(): FrameItem = FrameItem(uriString, displayName, isDark, userOverrideKeep = userOverrideKeep)
}

enum class ProjectStatus(val label: String) {
    DRAFT("Ready"),
    STACKING_DARKS("Reading darks"),
    STACKING_PASS1("Stacking"),
    STACKING_PASS2("Removing satellites"),
    PAUSED("Paused"),
    THERMAL_PAUSED("Cooling down"),
    COMPLETED("Finished"),
    FAILED("Stopped")
}

data class AstroEditParams(
    // Stretch & Tone
    val exposure: Float = 0.0f,
    val blackPoint: Float = 0.0f,
    val asinhStretch: Float = 12.0f,
    val midtoneGamma: Float = 1.0f,
    val highlightProtect: Float = 0.35f,
    val contrast: Float = 0.0f,
    // Nebula & Star Detail
    val lightPollution: Float = 0.65f,
    val lpGridSmoothness: Float = 0.5f,
    val nebulaHazeBoost: Float = 0.40f,
    val deconvStrength: Float = 0.35f,
    val deconvRadius: Float = 1.6f,
    val deconvEllipticity: Float = 0.0f,
    val deconvAngleDeg: Float = 0.0f,
    val deconvIterations: Int = 6,
    val starReduction: Float = 0.15f,
    // Color & Astro Noise
    val autoNeutralizeBg: Boolean = true,
    val temperature: Float = 0.0f,
    val tint: Float = 0.0f,
    val saturation: Float = 1.15f,
    val scnrGreen: Float = 0.35f,
    val chromaDenoise: Float = 0.35f,
    val lumaDenoise: Float = 0.15f,
    // Landscape
    val groundLift: Float = 0.0f
) {
    fun toFloatArray(): FloatArray = floatArrayOf(
        exposure,
        blackPoint,
        asinhStretch,
        midtoneGamma,
        highlightProtect,
        contrast,
        lightPollution,
        lpGridSmoothness,
        nebulaHazeBoost,
        deconvStrength,
        deconvRadius,
        deconvEllipticity,
        deconvAngleDeg,
        deconvIterations.toFloat(),
        starReduction,
        if (autoNeutralizeBg) 1f else 0f,
        temperature,
        tint,
        saturation,
        scnrGreen,
        chromaDenoise,
        lumaDenoise,
        groundLift
    )

    companion object {
        /** The stack as it came out, only encoded for the screen: the "before" in before/after. */
        val UNEDITED = AstroEditParams(
            asinhStretch = 0f, highlightProtect = 0f, lightPollution = 0f, nebulaHazeBoost = 0f, deconvStrength = 0f,
            starReduction = 0f, autoNeutralizeBg = false, saturation = 1f, scnrGreen = 0f, chromaDenoise = 0f, lumaDenoise = 0f
        )

        fun fromFloatArray(a: FloatArray): AstroEditParams {
            if (a.size < 22) return AstroEditParams()
            return AstroEditParams(
                exposure = a[0],
                blackPoint = a[1],
                asinhStretch = a[2],
                midtoneGamma = a[3],
                highlightProtect = a[4],
                contrast = a[5],
                lightPollution = a[6],
                lpGridSmoothness = a[7],
                nebulaHazeBoost = a[8],
                deconvStrength = a[9],
                deconvRadius = a[10],
                deconvEllipticity = a[11],
                deconvAngleDeg = a[12],
                deconvIterations = a[13].toInt(),
                starReduction = a[14],
                autoNeutralizeBg = a[15] > 0.5f,
                temperature = a[16],
                tint = a[17],
                saturation = a[18],
                scnrGreen = a[19],
                chromaDenoise = a[20],
                lumaDenoise = a[21],
                groundLift = a.getOrElse(22) { 0f }
            )
        }

        fun deepNebulaPreset(base: AstroEditParams) = base.copy(
            asinhStretch = (base.asinhStretch * 1.6f).coerceIn(12f, 95f),
            nebulaHazeBoost = 0.80f,
            starReduction = 0.35f,
            saturation = 1.35f,
            scnrGreen = 0.50f,
            chromaDenoise = 0.45f
        )

        fun milkyWayCrispPreset(base: AstroEditParams) = base.copy(
            contrast = 0.35f,
            nebulaHazeBoost = 0.65f,
            lightPollution = base.lightPollution.coerceAtLeast(0.80f),
            deconvStrength = 0.45f,
            saturation = 1.45f,
            scnrGreen = 0.40f
        )

        fun naturalDarkSkyPreset(base: AstroEditParams) = base.copy(
            asinhStretch = (base.asinhStretch * 0.70f).coerceIn(2f, 45f),
            nebulaHazeBoost = 0.22f,
            starReduction = 0.08f,
            contrast = 0.08f,
            saturation = 1.05f
        )
    }
}

data class StackProject(
    val id: String = UUID.randomUUID().toString().take(8),
    val name: String,
    val createdAtMs: Long = System.currentTimeMillis(),
    val updatedAtMs: Long = System.currentTimeMillis(),
    val mode: StackMode = StackMode.FREEZE_GROUND,
    val resolutionMode: ResolutionMode = ResolutionMode.FAST_10MP,
    val useSigmaClip: Boolean = true,
    val sigmaKappa: Float = 2.5f,
    val alignmentModel: AlignmentModel = AlignmentModel.HOMOGRAPHY,
    val skyMaskFeatherPx: Float = 18f,
    val hasCustomSkyMask: Boolean = false,
    val autoDiscardBadFrames: Boolean = true,
    val qualityPreset: QualityPreset = QualityPreset.AUTO_BALANCED,
    val thresholds: QualityThresholds = QualityThresholds(),
    val lightFrames: List<FrameItem> = emptyList(),
    val darkFrames: List<FrameItem> = emptyList(),
    val darksCompleted: Int = 0,
    val referenceIndex: Int = 0,
    val autoReference: Boolean = true,
    val status: ProjectStatus = ProjectStatus.DRAFT,
    val sigmaPass2Started: Boolean = false,
    val width: Int = 0,
    val height: Int = 0,
    val lastError: String? = null,
    val editParams: AstroEditParams = AstroEditParams(),
    val autoEditParams: AstroEditParams? = null,
    val engineVersion: Int = ENGINE_VERSION
) {
    val totalLightFrames: Int get() = lightFrames.size
    val pass1DoneCount: Int get() = lightFrames.count { it.pass1Done }
    val pass2DoneCount: Int get() = lightFrames.count { it.pass2Done }
    val acceptedCount: Int get() = lightFrames.count { it.stacked }
    val discardedCount: Int get() = lightFrames.count { it.pass1Done && !it.stacked }

    /** Frames whose keep/discard switch no longer matches the finished stack. */
    val pendingOverrides: Int get() = lightFrames.count { it.pass1Done && it.isAccepted(autoDiscardBadFrames) != it.stacked && it.rejectReason != RejectReason.ALIGN_FAILED && it.rejectReason != RejectReason.DECODE_ERROR }

    val usesPass2: Boolean get() = useSigmaClip && mode != StackMode.STAR_TRAILS
    val hasProgress: Boolean get() = darksCompleted > 0 || lightFrames.any { it.pass1Done }

    /** Ready to be stacked from scratch, keeping the photos, settings and manual frame choices. */
    fun reset(): StackProject = copy(
        lightFrames = lightFrames.map { it.withoutProgress() },
        darksCompleted = 0,
        sigmaPass2Started = false,
        width = 0,
        height = 0,
        status = ProjectStatus.DRAFT,
        lastError = null,
        engineVersion = ENGINE_VERSION
    )

    fun overallProgress(): Float {
        if (lightFrames.isEmpty()) return 0f
        if (status == ProjectStatus.COMPLETED) return 1f
        val hasP2 = usesPass2
        val totalUnits = darkFrames.size + lightFrames.size * (if (hasP2) 2 else 1)
        val doneUnits = darksCompleted + pass1DoneCount + (if (hasP2) pass2DoneCount else 0)
        return (doneUnits.toFloat() / totalUnits.coerceAtLeast(1)).coerceIn(0f, 1f)
    }
}

/** Bumped when saved edits or checkpoints from an older engine no longer mean the same thing. */
const val ENGINE_VERSION = 2

/** Rough costs of a stack, for warning people before they start rather than failing halfway. */
data class StackCost(val memoryBytes: Long, val checkpointBytes: Long)

fun estimateStackCost(width: Int, height: Int, mode: StackMode, sigmaClip: Boolean): StackCost {
    val px = width.toLong() * height
    val clip = sigmaClip && mode != StackMode.STAR_TRAILS
    val freeze = mode == StackMode.FREEZE_GROUND
    val sums = px * (14L + (if (clip) 12L else 0L) + (if (freeze) 15L else 0L))
    val pass2 = if (clip) px * 14L else 0L
    val frames = px * 6L * 3L // two decoded frames in flight and one being stacked
    return StackCost(memoryBytes = sums + pass2 + frames, checkpointBytes = sums + pass2)
}
