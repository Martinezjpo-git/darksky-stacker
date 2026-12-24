package com.darksky.stacker.skymap

import kotlin.math.cos

data class TimeWindow(val startMs: Long, val endMs: Long) {
    val minutes: Int get() = ((endMs - startMs) / 60_000L).toInt()
}

data class NightSample(val timeMs: Long, val sunAlt: Double, val moonAlt: Double, val coreAlt: Double)

data class NightPlan(
    val samples: List<NightSample>,
    val sunsetMs: Long?,
    val sunriseMs: Long?,
    val astroDark: TimeWindow?,       // Sun more than 18 degrees down
    val moonRiseMs: Long?,
    val moonSetMs: Long?,
    val moonIlluminated: Double,      // 0..1 in the middle of the night
    val moonWaxing: Boolean,
    val coreWindow: TimeWindow?,      // dark, Moon down (or thin), galactic core at least 10 degrees up
    val coreBestMs: Long?,
    val coreBestAlt: Double?,
    val coreBestAz: Double?
)

/** Works out when the sky is dark, moonless and has the Milky Way core up, for one night at one place. */
object NightPlanner {
    private const val STEP_MS = 5 * 60_000L
    const val CORE_RA = 17.761
    const val CORE_DEC = -29.008
    private const val CORE_MIN_ALT = 10.0
    private const val HORIZON = -0.833  // refraction plus the radius of the disc
    private const val THIN_MOON = 0.12  // a crescent this thin hardly brightens the sky

    /** @param noonMs local noon before the night in question */
    fun plan(noonMs: Long, latDeg: Double, lonDeg: Double): NightPlan {
        val samples = (0..288).map { i ->
            val t = noonMs + i * STEP_MS
            val frame = SkyFrame(latDeg, lonDeg, t)
            val (sunRa, sunDec) = AstronomyEngine.sunPosition(t)
            NightSample(
                timeMs = t,
                sunAlt = frame.direction(sunRa, sunDec).toHorizontal().altitudeDeg,
                moonAlt = AstronomyEngine.moonAltitudeDeg(AstronomyEngine.moonState(t), frame),
                coreAlt = frame.direction(CORE_RA, CORE_DEC).toHorizontal().altitudeDeg
            )
        }
        val sunset = crossing(samples, HORIZON, rising = false) { it.sunAlt }
        val sunrise = crossing(samples, HORIZON, rising = true) { it.sunAlt }
        val dark = longestWindow(samples) { it.sunAlt < -18.0 }?.let { w ->
            TimeWindow(
                crossing(samples, -18.0, rising = false) { it.sunAlt } ?: w.startMs,
                crossing(samples, -18.0, rising = true) { it.sunAlt } ?: w.endMs
            )
        }
        val middle = dark?.let { (it.startMs + it.endMs) / 2 } ?: (noonMs + 12 * 3_600_000L)
        val moon = AstronomyEngine.moonState(middle)
        val moonMatters = moon.illuminated > THIN_MOON
        val usable: (NightSample) -> Boolean = { it.sunAlt < -18.0 && it.coreAlt >= CORE_MIN_ALT && (!moonMatters || it.moonAlt < HORIZON) }
        val window = longestWindow(samples, usable)?.takeIf { it.minutes >= 10 }
        val best = window?.let { w -> samples.filter { it.timeMs in w.startMs..w.endMs }.maxByOrNull { it.coreAlt } }
        return NightPlan(
            samples = samples,
            sunsetMs = sunset,
            sunriseMs = sunrise,
            astroDark = dark,
            moonRiseMs = crossing(samples, HORIZON, rising = true) { it.moonAlt },
            moonSetMs = crossing(samples, HORIZON, rising = false) { it.moonAlt },
            moonIlluminated = moon.illuminated,
            moonWaxing = moon.waxing,
            coreWindow = window,
            coreBestMs = best?.timeMs,
            coreBestAlt = best?.coreAlt,
            coreBestAz = best?.let { SkyFrame(latDeg, lonDeg, it.timeMs).direction(CORE_RA, CORE_DEC).toHorizontal().azimuthDeg }
        )
    }

    private fun crossing(s: List<NightSample>, level: Double, rising: Boolean, value: (NightSample) -> Double): Long? {
        for (i in 1 until s.size) {
            val a = value(s[i - 1]) - level
            val b = value(s[i]) - level
            if (if (rising) a < 0 && b >= 0 else a >= 0 && b < 0) return s[i - 1].timeMs + (STEP_MS * (a / (a - b))).toLong()
        }
        return null
    }

    private fun longestWindow(s: List<NightSample>, ok: (NightSample) -> Boolean): TimeWindow? {
        var best: TimeWindow? = null
        var start = -1
        for (i in 0..s.size) {
            if (i < s.size && ok(s[i])) {
                if (start < 0) start = i
            } else if (start >= 0) {
                val w = TimeWindow(s[start].timeMs, s[i - 1].timeMs)
                if (best == null || w.endMs - w.startMs > best.endMs - best.startMs) best = w
                start = -1
            }
        }
        return best
    }
}

/** Longest exposure before stars visibly trail. */
object ShutterRule {
    /** NPF rule (F. Michaud, Societe Astronomique du Havre): accounts for aperture, pixel size and declination. */
    fun npfSeconds(focalMm: Double, aperture: Double, pixelPitchUm: Double, declinationDeg: Double, tolerance: Double = 1.0): Double {
        val drift = cos(Math.toRadians(declinationDeg)).coerceAtLeast(0.05)
        return tolerance * (16.856 * aperture + 0.0997 * focalMm + 13.713 * pixelPitchUm) / (focalMm * drift)
    }

    fun rule500Seconds(focalMm: Double, cropFactor: Double): Double = 500.0 / (focalMm * cropFactor)

    fun pixelPitchUm(sensorWidthMm: Double, megapixels: Double): Double =
        sensorWidthMm * 1000.0 / kotlin.math.sqrt(megapixels * 1_000_000.0 * 1.5)
}
