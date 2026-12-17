package com.darksky.stacker.skymap

import kotlin.math.*

enum class SkyObjectType(val label: String) {
    STAR("Star"),
    GALAXY("Galaxy"),
    NEBULA("Nebula"),
    CLUSTER("Cluster"),
    PLANET("Planet"),
    MOON("Moon"),
    SUN("Sun")
}

data class CelestialObject(
    val id: String,
    val name: String,
    val commonName: String,
    val type: SkyObjectType,
    val raHours: Double,   // Right Ascension in hours [0..24)
    val decDeg: Double,    // Declination in degrees [-90..+90]
    val magnitude: Double,
    val colorHex: Long = 0xFFFFFFFF
)

data class ConstellationLine(
    val name: String,
    val ra1: Double, val dec1: Double,
    val ra2: Double, val dec2: Double
)

data class HorizontalCoord(
    val azimuthDeg: Double,  // 0 = N, 90 = E, 180 = S, 270 = W
    val altitudeDeg: Double  // -90..+90
)

object AstronomyEngine {

    private const val DEG2RAD = PI / 180.0
    private const val RAD2DEG = 180.0 / PI

    fun julianDate(epochMillis: Long): Double = epochMillis / 86400000.0 + 2440587.5

    fun localSiderealTimeHours(epochMillis: Long, longitudeDeg: Double): Double {
        val jd = julianDate(epochMillis)
        val d = jd - 2451545.0
        val gmstDeg = (280.46061837 + 360.98564736629 * d) % 360.0
        val lstDeg = ((gmstDeg + longitudeDeg) % 360.0 + 360.0) % 360.0
        return lstDeg / 15.0
    }

    fun equatorialToHorizontal(
        raHours: Double,
        decDeg: Double,
        latDeg: Double,
        lonDeg: Double,
        epochMillis: Long
    ): HorizontalCoord {
        val lst = localSiderealTimeHours(epochMillis, lonDeg)
        val haRad = ((lst - raHours) * 15.0) * DEG2RAD
        val decRad = decDeg * DEG2RAD
        val latRad = latDeg * DEG2RAD

        val sinAlt = sin(decRad) * sin(latRad) + cos(decRad) * cos(latRad) * cos(haRad)
        val altRad = asin(sinAlt.coerceIn(-1.0, 1.0))

        val y = -sin(haRad)
        val x = tan(decRad) * cos(latRad) - sin(latRad) * cos(haRad)
        val azDeg = (atan2(y, x) * RAD2DEG + 360.0) % 360.0
        return HorizontalCoord(azDeg, altRad * RAD2DEG)
    }

    fun angularSeparationDeg(az1: Double, alt1: Double, az2: Double, alt2: Double): Double {
        val a1 = alt1 * DEG2RAD; val a2 = alt2 * DEG2RAD
        val dAz = (az1 - az2) * DEG2RAD
        val cosSep = (sin(a1) * sin(a2) + cos(a1) * cos(a2) * cos(dAz)).coerceIn(-1.0, 1.0)
        return acos(cosSep) * RAD2DEG
    }

    // --- Live Solar System Ephemeris (Schlyter low-precision orbital elements) ---
    private fun normDeg(d: Double): Double = ((d % 360.0) + 360.0) % 360.0

    fun computeSolarSystemObjects(epochMillis: Long): List<CelestialObject> {
        val d = julianDate(epochMillis) - 2451543.5
        val obl = (23.4393 - 3.563e-7 * d) * DEG2RAD

        // Sun
        val wSun = 282.9404 + 4.70935e-5 * d
        val eSun = 0.016709 - 1.151e-9 * d
        val mSun = normDeg(356.0470 + 0.9856002585 * d)
        val eAnomSun = mSun + RAD2DEG * eSun * sin(mSun * DEG2RAD) * (1.0 + eSun * cos(mSun * DEG2RAD))
        val xvSun = cos(eAnomSun * DEG2RAD) - eSun
        val yvSun = sin(eAnomSun * DEG2RAD) * sqrt(1.0 - eSun * eSun)
        val vSun = atan2(yvSun, xvSun) * RAD2DEG
        val rSun = hypot(xvSun, yvSun)
        val lonSun = normDeg(vSun + wSun)
        val xs = rSun * cos(lonSun * DEG2RAD)
        val ys = rSun * sin(lonSun * DEG2RAD)
        val sunRa = normDeg(atan2(ys * cos(obl), xs) * RAD2DEG) / 15.0
        val sunDec = atan2(ys * sin(obl), hypot(xs, ys * cos(obl))) * RAD2DEG

        val results = mutableListOf(
            CelestialObject("SUN", "Sun", "Sun", SkyObjectType.SUN, sunRa, sunDec, -26.7, 0xFFFFE066)
        )

        // Moon (simplified geocentric)
        val nM = normDeg(125.1228 - 0.0529538083 * d) * DEG2RAD
        val iM = 5.1454 * DEG2RAD
        val wM = normDeg(318.0634 + 0.1643573223 * d) * DEG2RAD
        val eM = 0.054900
        val mM = normDeg(115.3654 + 13.0649929509 * d) * DEG2RAD
        val eAnomM = mM + eM * sin(mM) * (1.0 + eM * cos(mM))
        val xvM = 60.2666 * (cos(eAnomM) - eM)
        val yvM = 60.2666 * sqrt(1.0 - eM * eM) * sin(eAnomM)
        val vM = atan2(yvM, xvM)
        val rM = hypot(xvM, yvM)
        val xhM = rM * (cos(nM) * cos(vM + wM) - sin(nM) * sin(vM + wM) * cos(iM))
        val yhM = rM * (sin(nM) * cos(vM + wM) + cos(nM) * sin(vM + wM) * cos(iM))
        val zhM = rM * (sin(vM + wM) * sin(iM))
        val xeM = xhM
        val yeM = yhM * cos(obl) - zhM * sin(obl)
        val zeM = yhM * sin(obl) + zhM * cos(obl)
        val moonRa = normDeg(atan2(yeM, xeM) * RAD2DEG) / 15.0
        val moonDec = atan2(zeM, hypot(xeM, yeM)) * RAD2DEG
        results += CelestialObject("MOON", "Moon", "Moon", SkyObjectType.MOON, moonRa, moonDec, -12.0, 0xFFE2E8F0)

        // Major Planets
        data class PlanetElem(
            val name: String, val n0: Double, val n1: Double, val i0: Double, val i1: Double,
            val w0: Double, val w1: Double, val a: Double, val e0: Double, val e1: Double,
            val m0: Double, val m1: Double, val mag: Double, val color: Long
        )
        val planets = listOf(
            PlanetElem("Mercury", 48.3313, 3.24587e-5, 7.0047, 5.0e-8, 29.1241, 1.01444e-5, 0.387098, 0.205635, 5.59e-10, 168.6562, 4.0923344368, 0.0, 0xFFD1D5DB),
            PlanetElem("Venus", 76.6799, 2.46590e-5, 3.3946, 2.75e-8, 54.8910, 1.38374e-5, 0.723330, 0.006773, -1.302e-9, 48.0052, 1.6021302244, -4.1, 0xFFFEF08A),
            PlanetElem("Mars", 49.5574, 2.11081e-5, 1.8497, -1.78e-8, 286.5016, 2.92961e-5, 1.523688, 0.093405, 2.516e-9, 18.6021, 0.5240207766, -0.5, 0xFFFCA5A5),
            PlanetElem("Jupiter", 100.4542, 2.76854e-5, 1.3030, -1.557e-7, 273.8777, 1.64505e-5, 5.20256, 0.048498, 4.469e-9, 19.8950, 0.0830853001, -2.5, 0xFFFDE68A),
            PlanetElem("Saturn", 113.6634, 2.38980e-5, 2.4886, -1.081e-7, 339.3939, 2.97661e-5, 9.55475, 0.055546, -9.499e-9, 316.9670, 0.0334442282, 0.4, 0xFFFCD34D)
        )

        for (p in planets) {
            val nP = normDeg(p.n0 + p.n1 * d) * DEG2RAD
            val iP = (p.i0 + p.i1 * d) * DEG2RAD
            val wP = normDeg(p.w0 + p.w1 * d) * DEG2RAD
            val eP = p.e0 + p.e1 * d
            val mP = normDeg(p.m0 + p.m1 * d) * DEG2RAD
            var eA = mP + eP * sin(mP) * (1.0 + eP * cos(mP))
            repeat(3) { eA -= (eA - eP * sin(eA) - mP) / (1.0 - eP * cos(eA)) }
            val xv = p.a * (cos(eA) - eP)
            val yv = p.a * sqrt(1.0 - eP * eP) * sin(eA)
            val v = atan2(yv, xv)
            val r = hypot(xv, yv)
            val xh = r * (cos(nP) * cos(v + wP) - sin(nP) * sin(v + wP) * cos(iP))
            val yh = r * (sin(nP) * cos(v + wP) + cos(nP) * sin(v + wP) * cos(iP))
            val zh = r * (sin(v + wP) * sin(iP))
            val xg = xh + xs
            val yg = yh + ys
            val zg = zh
            val xe = xg
            val ye = yg * cos(obl) - zg * sin(obl)
            val ze = yg * sin(obl) + zg * cos(obl)
            val ra = normDeg(atan2(ye, xe) * RAD2DEG) / 15.0
            val dec = atan2(ze, hypot(xe, ye)) * RAD2DEG
            results += CelestialObject(p.name.uppercase(), p.name, p.name, SkyObjectType.PLANET, ra, dec, p.mag, p.color)
        }
        return results
    }

    // --- Built-in Offline Deep-Sky & Bright Star Catalog (Southern & Northern Hemispheres) ---
    val catalogObjects: List<CelestialObject> = listOf(
        // Iconic Deep-Sky Objects (Nebulae, Galaxies, Clusters)
        CelestialObject("GALCORE", "Sgr A*", "Milky Way Core", SkyObjectType.GALAXY, 17.761, -29.008, 2.0, 0xFFFDE68A),
        CelestialObject("NGC3372", "NGC 3372", "Carina Nebula", SkyObjectType.NEBULA, 10.751, -59.867, 1.0, 0xFFF472B6),
        CelestialObject("LMC", "LMC", "Large Magellanic Cloud", SkyObjectType.GALAXY, 5.393, -69.756, 0.9, 0xFF93C5FD),
        CelestialObject("SMC", "SMC", "Small Magellanic Cloud", SkyObjectType.GALAXY, 0.878, -72.800, 2.7, 0xFF93C5FD),
        CelestialObject("M42", "M42", "Orion Nebula", SkyObjectType.NEBULA, 5.588, -5.391, 4.0, 0xFFF472B6),
        CelestialObject("M31", "M31", "Andromeda Galaxy", SkyObjectType.GALAXY, 0.712, 41.269, 3.4, 0xFF93C5FD),
        CelestialObject("M8", "M8", "Lagoon Nebula", SkyObjectType.NEBULA, 18.061, -24.383, 6.0, 0xFFF472B6),
        CelestialObject("M20", "M20", "Trifid Nebula", SkyObjectType.NEBULA, 18.043, -23.033, 6.3, 0xFFF472B6),
        CelestialObject("NGC5139", "NGC 5139", "Omega Centauri", SkyObjectType.CLUSTER, 13.446, -47.479, 3.7, 0xFFFCD34D),
        CelestialObject("NGC104", "NGC 104", "47 Tucanae", SkyObjectType.CLUSTER, 0.402, -72.081, 4.1, 0xFFFCD34D),
        CelestialObject("NGC2070", "NGC 2070", "Tarantula Nebula", SkyObjectType.NEBULA, 5.644, -69.100, 4.0, 0xFFF472B6),
        CelestialObject("M45", "M45", "Pleiades", SkyObjectType.CLUSTER, 3.783, 24.117, 1.6, 0xFFBAE6FD),
        CelestialObject("M16", "M16", "Eagle Nebula", SkyObjectType.NEBULA, 18.313, -13.783, 6.0, 0xFFF472B6),
        CelestialObject("M17", "M17", "Omega Nebula", SkyObjectType.NEBULA, 18.346, -16.183, 6.0, 0xFFF472B6),
        CelestialObject("NGC5128", "NGC 5128", "Centaurus A Galaxy", SkyObjectType.GALAXY, 13.424, -43.019, 6.8, 0xFF93C5FD),
        CelestialObject("NGC253", "NGC 253", "Sculptor Galaxy", SkyObjectType.GALAXY, 0.793, -25.288, 7.2, 0xFF93C5FD),
        CelestialObject("M33", "M33", "Triangulum Galaxy", SkyObjectType.GALAXY, 1.564, 30.660, 5.7, 0xFF93C5FD),
        CelestialObject("M51", "M51", "Whirlpool Galaxy", SkyObjectType.GALAXY, 13.498, 47.195, 8.4, 0xFF93C5FD),
        CelestialObject("M104", "M104", "Sombrero Galaxy", SkyObjectType.GALAXY, 12.667, -11.623, 8.0, 0xFF93C5FD),
        CelestialObject("NGC2237", "NGC 2237", "Rosette Nebula", SkyObjectType.NEBULA, 6.533, 5.050, 9.0, 0xFFF472B6),
        CelestialObject("IC434", "IC 434", "Horsehead Nebula", SkyObjectType.NEBULA, 5.683, -2.450, 6.8, 0xFFF472B6),
        CelestialObject("NGC7293", "NGC 7293", "Helix Nebula", SkyObjectType.NEBULA, 22.494, -20.837, 7.6, 0xFF67E8F9),
        CelestialObject("NGC7000", "NGC 7000", "North America Nebula", SkyObjectType.NEBULA, 20.983, 44.333, 4.0, 0xFFF472B6),
        CelestialObject("NGC4755", "NGC 4755", "Jewel Box Cluster", SkyObjectType.CLUSTER, 12.893, -60.367, 4.2, 0xFFFCD34D),
        CelestialObject("M7", "M7", "Ptolemy Cluster", SkyObjectType.CLUSTER, 17.898, -34.793, 3.3, 0xFFFCD34D),
        CelestialObject("M57", "M57", "Ring Nebula", SkyObjectType.NEBULA, 18.893, 33.029, 8.8, 0xFF67E8F9),
        CelestialObject("RHOOPH", "IC 4604", "Rho Ophiuchi Cloud", SkyObjectType.NEBULA, 16.426, -23.443, 4.6, 0xFFFBBF24),

        // Brightest Stars
        CelestialObject("SIRIUS", "α CMa", "Sirius", SkyObjectType.STAR, 6.752, -16.716, -1.46, 0xFFDBEAFE),
        CelestialObject("CANOPUS", "α Car", "Canopus", SkyObjectType.STAR, 6.399, -52.696, -0.74, 0xFFFEF9C3),
        CelestialObject("ALPHACEN", "α Cen", "Rigil Kentaurus", SkyObjectType.STAR, 14.660, -60.834, -0.27, 0xFFFEF08A),
        CelestialObject("ARCTURUS", "α Boo", "Arcturus", SkyObjectType.STAR, 14.261, 19.182, -0.05, 0xFFFDBA74),
        CelestialObject("VEGA", "α Lyr", "Vega", SkyObjectType.STAR, 18.616, 38.784, 0.03, 0xFFDBEAFE),
        CelestialObject("CAPELLA", "α Aur", "Capella", SkyObjectType.STAR, 5.278, 45.998, 0.08, 0xFFFEF08A),
        CelestialObject("RIGEL", "β Ori", "Rigel", SkyObjectType.STAR, 5.242, -8.202, 0.13, 0xFFBFDBFE),
        CelestialObject("PROCYON", "α CMi", "Procyon", SkyObjectType.STAR, 7.655, 5.225, 0.34, 0xFFFEF9C3),
        CelestialObject("ACHERNAR", "α Eri", "Achernar", SkyObjectType.STAR, 1.629, -57.237, 0.46, 0xFFBFDBFE),
        CelestialObject("BETELGEUSE", "α Ori", "Betelgeuse", SkyObjectType.STAR, 5.919, 7.407, 0.50, 0xFFFCA5A5),
        CelestialObject("HADAR", "β Cen", "Hadar", SkyObjectType.STAR, 14.064, -60.373, 0.61, 0xFFBFDBFE),
        CelestialObject("ALTAIR", "α Aql", "Altair", SkyObjectType.STAR, 19.846, 8.868, 0.76, 0xFFE0F2FE),
        CelestialObject("ACRUX", "α Cru", "Acrux", SkyObjectType.STAR, 12.443, -63.099, 0.76, 0xFFBFDBFE),
        CelestialObject("ALDEBARAN", "α Tau", "Aldebaran", SkyObjectType.STAR, 4.599, 16.509, 0.86, 0xFFFDBA74),
        CelestialObject("ANTARES", "α Sco", "Antares", SkyObjectType.STAR, 16.490, -26.432, 0.96, 0xFFFCA5A5),
        CelestialObject("SPICA", "α Vir", "Spica", SkyObjectType.STAR, 13.420, -11.161, 0.97, 0xFFBFDBFE),
        CelestialObject("POLLUX", "β Gem", "Pollux", SkyObjectType.STAR, 7.755, 28.026, 1.14, 0xFFFDE68A),
        CelestialObject("FOMALHAUT", "α PsA", "Fomalhaut", SkyObjectType.STAR, 22.961, -29.622, 1.16, 0xFFE0F2FE),
        CelestialObject("DENEB", "α Cyg", "Deneb", SkyObjectType.STAR, 20.690, 45.280, 1.25, 0xFFE0F2FE),
        CelestialObject("MIMOSA", "β Cru", "Mimosa", SkyObjectType.STAR, 12.795, -59.689, 1.25, 0xFFBFDBFE),
        CelestialObject("REGULUS", "α Leo", "Regulus", SkyObjectType.STAR, 10.140, 11.967, 1.35, 0xFFBFDBFE),
        CelestialObject("GACRUX", "γ Cru", "Gacrux", SkyObjectType.STAR, 12.519, -57.113, 1.63, 0xFFFCA5A5),
        CelestialObject("SHAULA", "λ Sco", "Shaula", SkyObjectType.STAR, 17.560, -37.104, 1.63, 0xFFBFDBFE),
        CelestialObject("BELLATRIX", "γ Ori", "Bellatrix", SkyObjectType.STAR, 5.419, 6.350, 1.64, 0xFFBFDBFE),
        CelestialObject("ALNILAM", "ε Ori", "Alnilam", SkyObjectType.STAR, 5.603, -1.202, 1.69, 0xFFBFDBFE),
        CelestialObject("POLARIS", "α UMi", "Polaris", SkyObjectType.STAR, 2.530, 89.264, 1.98, 0xFFFEF9C3)
    )

    // Key Constellation Stick Figures (Southern Cross, Orion, Scorpius, Sagittarius, Cygnus, Cassiopeia, Ursa Major)
    val constellationLines: List<ConstellationLine> = listOf(
        // Crux (Southern Cross)
        ConstellationLine("Crux", 12.443, -63.099, 12.519, -57.113),
        ConstellationLine("Crux", 12.795, -59.689, 12.252, -58.749),
        // Centaurus Pointers
        ConstellationLine("Centaurus", 14.660, -60.834, 14.064, -60.373),
        // Orion
        ConstellationLine("Orion", 5.919, 7.407, 5.419, 6.350),
        ConstellationLine("Orion", 5.919, 7.407, 5.679, -1.943),
        ConstellationLine("Orion", 5.419, 6.350, 5.533, -0.299),
        ConstellationLine("Orion", 5.533, -0.299, 5.603, -1.202),
        ConstellationLine("Orion", 5.603, -1.202, 5.679, -1.943),
        ConstellationLine("Orion", 5.533, -0.299, 5.242, -8.202),
        ConstellationLine("Orion", 5.679, -1.943, 5.796, -9.670),
        ConstellationLine("Orion", 5.242, -8.202, 5.796, -9.670),
        // Scorpius
        ConstellationLine("Scorpius", 16.006, -19.805, 16.091, -22.622),
        ConstellationLine("Scorpius", 16.091, -22.622, 16.490, -26.432),
        ConstellationLine("Scorpius", 16.490, -26.432, 16.836, -34.293),
        ConstellationLine("Scorpius", 16.836, -34.293, 17.202, -43.239),
        ConstellationLine("Scorpius", 17.202, -43.239, 17.622, -42.998),
        ConstellationLine("Scorpius", 17.622, -42.998, 17.708, -39.030),
        ConstellationLine("Scorpius", 17.708, -39.030, 17.560, -37.104),
        // Sagittarius (Teapot)
        ConstellationLine("Sagittarius", 18.466, -29.828, 18.350, -34.385),
        ConstellationLine("Sagittarius", 18.350, -34.385, 19.043, -29.880),
        ConstellationLine("Sagittarius", 19.043, -29.880, 18.921, -26.297),
        ConstellationLine("Sagittarius", 18.921, -26.297, 18.466, -25.422),
        ConstellationLine("Sagittarius", 18.466, -25.422, 18.466, -29.828),
        ConstellationLine("Sagittarius", 18.097, -30.424, 18.466, -29.828),
        ConstellationLine("Sagittarius", 18.097, -30.424, 18.350, -34.385),
        // Cygnus (Northern Cross)
        ConstellationLine("Cygnus", 20.690, 45.280, 20.370, 40.257),
        ConstellationLine("Cygnus", 20.370, 40.257, 19.512, 27.960),
        ConstellationLine("Cygnus", 19.750, 45.131, 20.370, 40.257),
        ConstellationLine("Cygnus", 20.370, 40.257, 20.770, 33.970),
        // Cassiopeia (W)
        ConstellationLine("Cassiopeia", 0.153, 59.150, 0.675, 56.537),
        ConstellationLine("Cassiopeia", 0.675, 56.537, 0.945, 60.717),
        ConstellationLine("Cassiopeia", 0.945, 60.717, 1.430, 60.235),
        ConstellationLine("Cassiopeia", 1.430, 60.235, 1.907, 63.670),
        // Ursa Major (Big Dipper)
        ConstellationLine("Ursa Major", 11.062, 61.751, 11.031, 56.382),
        ConstellationLine("Ursa Major", 11.031, 56.382, 11.897, 53.695),
        ConstellationLine("Ursa Major", 11.897, 53.695, 12.257, 57.033),
        ConstellationLine("Ursa Major", 12.257, 57.033, 12.900, 55.960),
        ConstellationLine("Ursa Major", 12.900, 55.960, 13.399, 54.925),
        ConstellationLine("Ursa Major", 13.399, 54.925, 13.792, 49.313)
    )
}
