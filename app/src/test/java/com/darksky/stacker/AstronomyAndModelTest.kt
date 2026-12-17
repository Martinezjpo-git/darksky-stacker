package com.darksky.stacker

import com.darksky.stacker.model.*
import com.darksky.stacker.skymap.AstronomyEngine
import org.junit.Assert.*
import org.junit.Test

class AstronomyAndModelTest {

    @Test
    fun editParamsRoundTripPreservesAll22Dials() {
        val original = AstroEditParams(
            exposure = 1.25f,
            blackPoint = 0.08f,
            asinhStretch = 42.5f,
            midtoneGamma = 1.15f,
            highlightProtect = 0.45f,
            contrast = 0.18f,
            lightPollution = 0.72f,
            lpGridSmoothness = 0.6f,
            nebulaHazeBoost = 0.55f,
            deconvStrength = 0.48f,
            deconvRadius = 2.1f,
            deconvEllipticity = 0.35f,
            deconvAngleDeg = 127.0f,
            deconvIterations = 9,
            starReduction = 0.25f,
            autoNeutralizeBg = true,
            temperature = -0.15f,
            tint = 0.05f,
            saturation = 1.32f,
            scnrGreen = 0.44f,
            chromaDenoise = 0.40f,
            lumaDenoise = 0.22f
        )
        val restored = AstroEditParams.fromFloatArray(original.toFloatArray())
        assertEquals(original, restored)
    }

    @Test
    fun frameAutoDiscardAndManualOverrideWork() {
        val blurry = FrameItem(
            uriString = "content://test/1",
            displayName = "DSC0001.ARW",
            analyzed = true,
            rejectReason = RejectReason.BLURRY
        )
        assertFalse(blurry.isAccepted(autoDiscard = true))
        assertTrue(blurry.isAccepted(autoDiscard = false))
        assertTrue(blurry.copy(userOverrideKeep = true).isAccepted(autoDiscard = true))
    }

    @Test
    fun astronomyEngineComputesValidCoordinatesAndPlanets() {
        // J2000.0 epoch: 2000-01-01T12:00:00Z = 946728000000L -> JD 2451545.0
        val jd = AstronomyEngine.julianDate(946728000000L)
        assertEquals(2451545.0, jd, 1e-4)

        // Check Southern Cross (Acrux) from Brisbane (-27.47, 153.02)
        val acrux = AstronomyEngine.catalogObjects.first { it.id == "ACRUX" }
        val hc = AstronomyEngine.equatorialToHorizontal(acrux.raHours, acrux.decDeg, -27.47, 153.02, 1765960000000L)
        assertTrue(hc.azimuthDeg in 0.0..360.0)
        assertTrue(hc.altitudeDeg in -90.0..90.0)

        // Check Solar System ephemeris returns Sun, Moon, and 5 naked-eye planets
        val solar = AstronomyEngine.computeSolarSystemObjects(1765960000000L)
        assertEquals(7, solar.size)
        for (obj in solar) {
            assertTrue("RA in [0, 24): ${obj.name}", obj.raHours in 0.0..24.0)
            assertTrue("Dec in [-90, 90]: ${obj.name}", obj.decDeg in -90.0..90.0)
        }
    }
}
