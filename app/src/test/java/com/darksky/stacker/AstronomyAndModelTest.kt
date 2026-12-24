package com.darksky.stacker

import com.darksky.stacker.model.*
import com.darksky.stacker.skymap.*
import org.junit.Assert.*
import org.junit.Test

class AstronomyAndModelTest {

    // --- Models ---

    @Test
    fun editParamsSurviveTheTripToNativeCode() {
        val original = AstroEditParams(
            exposure = 1.25f, blackPoint = 0.08f, asinhStretch = 42.5f, midtoneGamma = 1.15f, highlightProtect = 0.45f, contrast = 0.18f,
            lightPollution = 0.72f, lpGridSmoothness = 0.6f, nebulaHazeBoost = 0.55f, deconvStrength = 0.48f, deconvRadius = 2.1f,
            deconvEllipticity = 0.35f, deconvAngleDeg = 127.0f, deconvIterations = 9, starReduction = 0.25f, autoNeutralizeBg = false,
            temperature = -0.15f, tint = 0.05f, saturation = 1.32f, scnrGreen = 0.44f, chromaDenoise = 0.40f, lumaDenoise = 0.22f, groundLift = 1.5f
        )
        assertEquals(23, original.toFloatArray().size)
        assertEquals(original, AstroEditParams.fromFloatArray(original.toFloatArray()))
        // Edits saved before the foreground dial existed still load
        assertEquals(original.copy(groundLift = 0f), AstroEditParams.fromFloatArray(original.toFloatArray().copyOf(22)))
    }

    @Test
    fun automaticVerdictCanBeOverruled() {
        val blurry = FrameItem("content://test/1", "DSC0001.ARW", analyzed = true, rejectReason = RejectReason.BLURRY)
        assertFalse(blurry.isAccepted(autoDiscard = true))
        assertTrue(blurry.isAccepted(autoDiscard = false))
        assertTrue(blurry.copy(userOverrideKeep = true).isAccepted(autoDiscard = true))
    }

    @Test
    fun countsFollowWhatWasReallyStacked() {
        fun frame(stacked: Boolean, reason: RejectReason = RejectReason.OK, keep: Boolean? = null) =
            FrameItem("u", "n", analyzed = true, rejectReason = reason, userOverrideKeep = keep, pass1Done = true, stacked = stacked)
        val p = StackProject(
            name = "t",
            lightFrames = listOf(
                frame(true),
                frame(true, keep = false),                                // switched off after stacking
                frame(false, RejectReason.BLURRY),
                frame(false, RejectReason.BLURRY, keep = true),           // switched on after stacking
                frame(false, RejectReason.ALIGN_FAILED, keep = true)      // cannot be used, whatever the switch says
            )
        )
        assertEquals(2, p.acceptedCount)
        assertEquals(3, p.discardedCount)
        assertEquals(2, p.pendingOverrides)
        val again = p.reset()
        assertEquals(0, again.acceptedCount)
        assertFalse(again.hasProgress)
        assertEquals(false, again.lightFrames[1].userOverrideKeep)
        assertEquals(true, again.lightFrames[3].userOverrideKeep)
    }

    @Test
    fun framesSortInShootingOrder() {
        val names = listOf("IMG_10.CR3", "IMG_9.CR3", "IMG_100.CR3", "img_1.CR3").sortedWith { a, b -> naturalCompare(a, b) }
        assertEquals(listOf("img_1.CR3", "IMG_9.CR3", "IMG_10.CR3", "IMG_100.CR3"), names)
        assertEquals(0, naturalCompare("DSC007", "DSC7"))
    }

    // --- Astronomy. Expected values from the PyEphem library. ---

    @Test
    fun julianDateAndGalacticCentre() {
        assertEquals(2451545.0, AstronomyEngine.julianDate(946728000000L), 1e-6) // J2000.0
        val (ra, dec) = AstronomyEngine.galacticToEquatorial(0.0, 0.0)
        assertEquals(17.7603, ra, 0.001)
        assertEquals(-28.936, dec, 0.01)
    }

    @Test
    fun directionsAgreeWithTheTextbookFormula() {
        val t = 1765960000000L
        val frame = SkyFrame(-27.47, 153.02, t)
        for (o in AstronomyEngine.catalogObjects) {
            val a = frame.direction(o.raHours, o.decDeg)
            val b = AstronomyEngine.equatorialToHorizontal(o.raHours, o.decDeg, -27.47, 153.02, t).let { SkyVector.fromHorizontal(it.azimuthDeg, it.altitudeDeg) }
            assertEquals(o.name, 1.0, a.dot(b), 1e-9)
        }
    }

    @Test
    fun solarSystemHasSunMoonAndNakedEyePlanets() {
        val all = AstronomyEngine.computeSolarSystemObjects(1765960000000L)
        assertEquals(7, all.size)
        assertTrue(all.all { it.raHours in 0.0..24.0 && it.decDeg in -90.0..90.0 })
    }

    @Test
    fun fullMoonIsFullAndNewMoonIsNew() {
        assertTrue(AstronomyEngine.moonState(MOON_FULL).illuminated > 0.99)
        assertTrue(AstronomyEngine.moonState(MOON_NEW).illuminated < 0.01)
    }

    @Test
    fun winterNightInBrisbaneHasTheCoreOverhead() {
        val plan = NightPlanner.plan(WINTER_NOON, -27.47, 153.02)
        val dark = plan.astroDark!!
        assertTrue("dark for ${dark.minutes} min", dark.minutes in 600..680)
        assertTrue("moon ${plan.moonIlluminated}", plan.moonIlluminated < 0.12)
        assertTrue("window ${plan.coreWindow!!.minutes}", plan.coreWindow!!.minutes > 420)
        // At 27.5 S the core (29 S) passes within two degrees of the zenith
        assertTrue("best ${plan.coreBestAlt}", plan.coreBestAlt!! > 87.0)
    }

    @Test
    fun decemberNightHasNoCore() = assertNull(NightPlanner.plan(DECEMBER_NOON, -27.47, 153.02).coreWindow)

    @Test
    fun arcticSummerNeverGetsDark() = assertNull(NightPlanner.plan(WINTER_NOON, 69.6, 18.9).astroDark)

    @Test
    fun shutterRules() {
        val pitch = ShutterRule.pixelPitchUm(35.9, 42.4)
        assertEquals(4.5, pitch, 0.05)
        assertEquals(20.8, ShutterRule.rule500Seconds(24.0, 1.0), 0.1)
        val equator = ShutterRule.npfSeconds(24.0, 1.8, pitch, 0.0)
        assertTrue(equator in 3.8..4.1)
        assertTrue("stars near the pole move less", ShutterRule.npfSeconds(24.0, 1.8, pitch, -80.0) > 4 * equator)
    }

    private companion object {
        const val MOON_FULL = 1_782_777_395_513L
        const val MOON_NEW = 1_781_492_044_817L
        const val WINTER_NOON = 1_781_488_800_000L
        const val DECEMBER_NOON = 1_798_077_600_000L
    }
}
