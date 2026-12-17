package com.darksky.stacker.model

import java.util.UUID

enum class StackMode(val nativeValue: Int, val label: String, val subtitle: String) {
    FREEZE_GROUND(0, "Milky Way + Landscape", "Aligns stars & keeps foreground sharp"),
    SKY_ONLY(1, "Sky Only / Deep Sky", "Full-frame alignment for telephoto or sky shots"),
    STAR_TRAILS(2, "Star Trails", "Lighten blend for smooth star streaks")
}

enum class ResolutionMode(val halfSize: Boolean, val label: String, val subtitle: String) {
    FAST_10MP(true, "Fast 10 MP (2×2 Bin)", "~4× faster, higher SNR, great for mobile & web"),
    FULL_42MP(false, "Full Resolution (42 MP)", "Maximum detail for large prints & deep crops")
}

enum class AlignmentModel(val nativeValue: Int, val label: String) {
    HOMOGRAPHY(0, "Projective (Wide-Angle)"),
    AFFINE(1, "Affine (Telephoto)")
}

enum class RejectReason(val code: Int, val label: String) {
    OK(0, "Good"),
    TOO_FEW_STARS(1, "Too Few Stars"),
    BLURRY(2, "Out of Focus / Blurry"),
    TRAILED(3, "Star Trailing"),
    CLOUDY_OR_BRIGHT(4, "Cloudy / Bright Sky"),
    DECODE_ERROR(5, "Read Error"),
    ALIGN_FAILED(6, "Alignment Failed");

    companion object {
        fun fromCode(code: Int): RejectReason = entries.firstOrNull { it.code == code } ?: OK
    }
}

enum class QualityPreset(val label: String) {
    AUTO_BALANCED("Auto Balanced"),
    STRICT("Strict (Sharpest Only)"),
    LENIENT("Lenient (Keep More)"),
    KEEP_ALL("Keep All"),
    CUSTOM("Custom Dials")
}

data class QualityThresholds(
    val minStars: Int = 12,
    val maxFwhm: Float = 7.5f,
    val maxEccentricity: Float = 0.58f,
    val maxSkyBackground: Float = 0.35f,
    val starDetectSigma: Float = 5.0f,
    val keepTopPercent: Int = 85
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
            QualityPreset.STRICT -> QualityThresholds(minStars = 18, maxFwhm = 5.2f, maxEccentricity = 0.42f, maxSkyBackground = 0.25f, keepTopPercent = 70)
            QualityPreset.AUTO_BALANCED -> QualityThresholds()
            QualityPreset.LENIENT -> QualityThresholds(minStars = 8, maxFwhm = 10.5f, maxEccentricity = 0.72f, maxSkyBackground = 0.50f, keepTopPercent = 95)
            QualityPreset.KEEP_ALL -> QualityThresholds(minStars = 4, maxFwhm = 25.0f, maxEccentricity = 0.99f, maxSkyBackground = 0.99f, keepTopPercent = 100)
            QualityPreset.CUSTOM -> QualityThresholds()
        }
    }
}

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
    val homography: DoubleArray = doubleArrayOf(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0),
    val pass1Done: Boolean = false,
    val pass2Done: Boolean = false
) {
    fun isAccepted(autoDiscard: Boolean): Boolean {
        userOverrideKeep?.let { return it }
        if (!autoDiscard) return rejectReason != RejectReason.DECODE_ERROR && rejectReason != RejectReason.ALIGN_FAILED
        return rejectReason == RejectReason.OK
    }
}

enum class ProjectStatus(val label: String) {
    DRAFT("Ready to Stack"),
    STACKING_DARKS("Calibrating Darks"),
    STACKING_PASS1("Aligning & Stacking"),
    STACKING_PASS2("Removing Planes/Satellites"),
    PAUSED("Paused"),
    THERMAL_PAUSED("Cooling Down"),
    COMPLETED("Completed"),
    FAILED("Error")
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
    val lumaDenoise: Float = 0.15f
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
        lumaDenoise
    )

    companion object {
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
                lumaDenoise = a[21]
            )
        }

        fun deepNebulaPreset(base: AstroEditParams) = base.copy(
            asinhStretch = (base.asinhStretch * 1.45f).coerceIn(18f, 90f),
            nebulaHazeBoost = 0.72f,
            starReduction = 0.35f,
            saturation = 1.35f,
            scnrGreen = 0.50f,
            chromaDenoise = 0.45f
        )

        fun milkyWayCrispPreset(base: AstroEditParams) = base.copy(
            contrast = 0.22f,
            nebulaHazeBoost = 0.52f,
            lightPollution = 0.75f,
            deconvStrength = 0.45f,
            saturation = 1.25f,
            scnrGreen = 0.40f
        )

        fun naturalDarkSkyPreset(base: AstroEditParams) = base.copy(
            asinhStretch = (base.asinhStretch * 0.75f).coerceIn(4f, 45f),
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
    val status: ProjectStatus = ProjectStatus.DRAFT,
    val sigmaPass2Started: Boolean = false,
    val width: Int = 0,
    val height: Int = 0,
    val lastError: String? = null,
    val editParams: AstroEditParams = AstroEditParams(),
    val autoEditParams: AstroEditParams? = null
) {
    val totalLightFrames: Int get() = lightFrames.size
    val pass1DoneCount: Int get() = lightFrames.count { it.pass1Done }
    val pass2DoneCount: Int get() = lightFrames.count { it.pass2Done }
    val acceptedCount: Int get() = lightFrames.count { it.analyzed && it.isAccepted(autoDiscardBadFrames) }
    val discardedCount: Int get() = lightFrames.count { it.analyzed && !it.isAccepted(autoDiscardBadFrames) }

    fun overallProgress(): Float {
        if (lightFrames.isEmpty()) return 0f
        if (status == ProjectStatus.COMPLETED) return 1f
        val hasP2 = useSigmaClip && mode != StackMode.STAR_TRAILS
        val totalUnits = darkFrames.size + lightFrames.size * (if (hasP2) 2 else 1)
        val doneUnits = darksCompleted + pass1DoneCount + (if (hasP2) pass2DoneCount else 0)
        return (doneUnits.toFloat() / totalUnits.coerceAtLeast(1)).coerceIn(0f, 1f)
    }
}
