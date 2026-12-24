package com.darksky.stacker.model

/**
 * Every editor setting with its default. Names and order must match edit_params.def on the C++ side, which a
 * unit test checks. Names are also what project files store, so renaming one drops it from saved edits.
 */
@Suppress("EnumEntryName")
enum class EditKey(val default: Float) {
    exposure(0.0f),
    blackPoint(0.0f),
    asinhStretch(12.0f),
    midtoneGamma(1.0f),
    highlightProtect(0.35f),
    contrast(0.0f),
    lightPollution(0.65f),
    lpGridSmoothness(0.5f),
    nebulaHazeBoost(0.40f),
    deconvStrength(0.35f),
    deconvRadius(1.6f),
    deconvEllipticity(0.0f),
    deconvAngleDeg(0.0f),
    deconvIterations(6.0f),
    starReduction(0.15f),
    autoNeutralizeBg(1.0f),
    temperature(0.0f),
    tint(0.0f),
    saturation(1.15f),
    scnrGreen(0.35f),
    chromaDenoise(0.35f),
    lumaDenoise(0.15f),
    groundLift(0.0f),
    starAmount(1.0f),
    starThin(0.0f),
    starBrightness(0.0f),
    starHalo(0.0f),
    starRound(0.0f),
    starSaturation(1.0f),
    starColour(0.0f),
    defringe(0.0f),
    starGlow(0.0f),
    starSpikes(0.0f),
    spikeLength(0.4f),
    spikeAngle(0.0f),
    stretchType(0.0f),
    ghsShape(1.0f),
    ghsFocus(0.5f),
    whitePoint(1.0f),
    shadows(0.0f),
    highlights(0.0f),
    vignetteFix(0.0f),
    banding(0.0f),
    hotPixels(0.0f),
    structure(0.0f),
    darkLanes(0.0f),
    coreRecover(0.0f),
    redNebula(0.0f),
    fineDetail(0.0f),
    wbRed(1.0f),
    wbBlue(1.0f),
    vibrance(0.0f),
    shadowHue(220.0f),
    shadowTint(0.0f),
    lightHue(40.0f),
    lightTint(0.0f),
    hueRed(0.0f),
    hueYellow(0.0f),
    hueGreen(0.0f),
    hueCyan(0.0f),
    hueBlue(0.0f),
    hueMagenta(0.0f),
    satRed(0.0f),
    satYellow(0.0f),
    satGreen(0.0f),
    satCyan(0.0f),
    satBlue(0.0f),
    satMagenta(0.0f),
    lumRed(0.0f),
    lumYellow(0.0f),
    lumGreen(0.0f),
    lumCyan(0.0f),
    lumBlue(0.0f),
    lumMagenta(0.0f),
    curve0(0.0f),
    curve1(0.0f),
    curve2(0.0f),
    curve3(0.0f),
    curve4(0.0f),
    redCurve0(0.0f),
    redCurve1(0.0f),
    redCurve2(0.0f),
    redCurve3(0.0f),
    redCurve4(0.0f),
    greenCurve0(0.0f),
    greenCurve1(0.0f),
    greenCurve2(0.0f),
    greenCurve3(0.0f),
    greenCurve4(0.0f),
    blueCurve0(0.0f),
    blueCurve1(0.0f),
    blueCurve2(0.0f),
    blueCurve3(0.0f),
    blueCurve4(0.0f),
    groundWarmth(0.0f),
    groundSaturation(1.0f),
    groundContrast(0.0f),
    groundDetail(0.0f),
    groundDenoise(0.0f),
    vignette(0.0f),
    rotate90(0.0f),
    flipH(0.0f),
    flipV(0.0f),
    straighten(0.0f),
    cropLeft(0.0f),
    cropTop(0.0f),
    cropRight(1.0f),
    cropBottom(1.0f),
    layer(0.0f),
    aiStars(0.0f),
    aiNoise(0.0f)
}

/** A line healed over with its surroundings, in fractions of the picture's long edge. */
data class HealStroke(val x0: Float, val y0: Float, val x1: Float, val y1: Float, val radius: Float)

/** One complete edit. Immutable: [with] returns a changed copy, so undo is a list of these. */
class AstroEditParams private constructor(private val values: FloatArray, val heal: List<HealStroke>) {
    constructor() : this(FloatArray(EditKey.entries.size) { EditKey.entries[it].default }, emptyList())

    operator fun get(key: EditKey): Float = values[key.ordinal]
    fun isOn(key: EditKey): Boolean = this[key] > 0.5f

    fun with(vararg changes: Pair<EditKey, Float>): AstroEditParams {
        val v = values.copyOf()
        for ((k, x) in changes) v[k.ordinal] = x
        return AstroEditParams(v, heal)
    }

    fun withHeal(strokes: List<HealStroke>) = AstroEditParams(values, strokes)

    /** This edit with the crop, rotation and healed spots of [other]: what a look must not touch. */
    fun framedLike(other: AstroEditParams): AstroEditParams = AstroEditParams(
        FloatArray(values.size) { if (EditKey.entries[it] in FRAME_KEYS) other.values[it] else values[it] }, other.heal
    )

    /** This edit as a look for [other]: also leaves its choice of AI or not as it is. */
    fun lookFor(other: AstroEditParams): AstroEditParams =
        framedLike(other).with(EditKey.aiStars to other[EditKey.aiStars], EditKey.aiNoise to other[EditKey.aiNoise])

    /** Settings in enum order, then five numbers per healed stroke. */
    fun toFloatArray(): FloatArray {
        val out = values.copyOf(values.size + heal.size * 5)
        heal.forEachIndexed { i, s ->
            val at = values.size + i * 5
            out[at] = s.x0; out[at + 1] = s.y0; out[at + 2] = s.x1; out[at + 3] = s.y1; out[at + 4] = s.radius
        }
        return out
    }

    override fun equals(other: Any?): Boolean = other is AstroEditParams && values.contentEquals(other.values) && heal == other.heal
    override fun hashCode(): Int = values.contentHashCode() * 31 + heal.hashCode()
    override fun toString(): String = EditKey.entries.filter { this[it] != it.default }.joinToString(prefix = "Edit(", postfix = ", heal=${heal.size})") { "${it.name}=${this[it]}" }

    companion object {
        /** Number of settings up to version 1.2, whose files store them as a bare list in this order. */
        const val LEGACY_COUNT = 23

        val FRAME_KEYS: Set<EditKey> = setOf(
            EditKey.rotate90, EditKey.flipH, EditKey.flipV, EditKey.straighten,
            EditKey.cropLeft, EditKey.cropTop, EditKey.cropRight, EditKey.cropBottom, EditKey.layer
        )
        val CROP_KEYS: List<EditKey> = listOf(EditKey.cropLeft, EditKey.cropTop, EditKey.cropRight, EditKey.cropBottom)

        /** The stack as it came out, only encoded for the screen: the "before" in before/after. */
        val UNEDITED: AstroEditParams = AstroEditParams().with(
            EditKey.asinhStretch to 0f, EditKey.highlightProtect to 0f, EditKey.lightPollution to 0f, EditKey.nebulaHazeBoost to 0f,
            EditKey.deconvStrength to 0f, EditKey.starReduction to 0f, EditKey.autoNeutralizeBg to 0f, EditKey.saturation to 1f,
            EditKey.scnrGreen to 0f, EditKey.chromaDenoise to 0f, EditKey.lumaDenoise to 0f
        )

        /** Reads [toFloatArray], or the shorter lists of older versions. Missing settings get their defaults. */
        fun fromFloatArray(a: FloatArray): AstroEditParams {
            if (a.size < LEGACY_COUNT - 1) return AstroEditParams()
            val n = EditKey.entries.size
            val v = FloatArray(n) { i -> a.getOrNull(i)?.takeIf { it.isFinite() } ?: EditKey.entries[i].default }
            val strokes = (n until a.size - 4 step 5).map { HealStroke(a[it], a[it + 1], a[it + 2], a[it + 3], a[it + 4]) }
            return AstroEditParams(v, strokes)
        }

        fun of(values: Map<String, Float>, heal: List<HealStroke>): AstroEditParams = AstroEditParams(
            FloatArray(EditKey.entries.size) { i -> values[EditKey.entries[i].name]?.takeIf { it.isFinite() } ?: EditKey.entries[i].default }, heal
        )
    }
}

/** A starting point: takes the settings measured from the picture and leans them one way. */
class Look(val name: String, val make: (AstroEditParams) -> AstroEditParams) {
    companion object {
        val builtIn: List<Look> = listOf(
            Look("Auto") { it },
            Look("Milky Way") {
                it.with(
                    EditKey.contrast to 0.30f, EditKey.nebulaHazeBoost to 0.60f, EditKey.structure to 0.35f, EditKey.darkLanes to 0.35f,
                    EditKey.lightPollution to it[EditKey.lightPollution].coerceAtLeast(0.80f), EditKey.saturation to 1.45f,
                    EditKey.starReduction to 0.40f, EditKey.starThin to it[EditKey.starThin].coerceAtLeast(0.20f)
                )
            },
            Look("Fewer stars") {
                it.with(EditKey.starThin to 0.42f, EditKey.starReduction to 0.55f, EditKey.starHalo to 0.4f, EditKey.structure to 0.2f)
            },
            Look("Nebula") {
                it.with(
                    EditKey.asinhStretch to (it[EditKey.asinhStretch] * 1.5f).coerceIn(12f, 95f), EditKey.nebulaHazeBoost to 0.75f, EditKey.redNebula to 0.6f,
                    EditKey.structure to 0.4f, EditKey.starThin to 0.35f, EditKey.starReduction to 0.6f, EditKey.saturation to 1.35f, EditKey.chromaDenoise to 0.5f
                )
            },
            Look("Dark dust") {
                it.with(EditKey.darkLanes to 0.9f, EditKey.structure to 0.3f, EditKey.contrast to 0.35f, EditKey.shadows to -0.25f, EditKey.starReduction to 0.5f, EditKey.starThin to 0.3f)
            },
            Look("Natural") {
                it.with(
                    EditKey.asinhStretch to (it[EditKey.asinhStretch] * 0.70f).coerceIn(2f, 45f), EditKey.nebulaHazeBoost to 0.22f, EditKey.starReduction to 0.08f,
                    EditKey.starThin to 0f, EditKey.contrast to 0.08f, EditKey.saturation to 1.05f
                )
            },
            Look("Soft glow") {
                it.with(EditKey.starGlow to 0.55f, EditKey.starThin to 0.35f, EditKey.starSaturation to 1.4f, EditKey.starColour to 0.8f, EditKey.contrast to 0.1f)
            },
            Look("Blue hour") {
                it.with(EditKey.shadowHue to 222f, EditKey.shadowTint to 0.5f, EditKey.lightHue to 35f, EditKey.lightTint to 0.35f, EditKey.vibrance to 0.3f)
            },
            Look("No stars") { it.with(EditKey.starAmount to 0f, EditKey.structure to 0.25f) },
            Look("Black and white") { it.with(EditKey.saturation to 0f, EditKey.vibrance to 0f, EditKey.contrast to 0.35f, EditKey.structure to 0.35f) }
        )
    }
}
