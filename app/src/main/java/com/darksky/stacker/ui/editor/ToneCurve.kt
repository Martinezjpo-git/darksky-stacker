package com.darksky.stacker.ui.editor

import kotlin.math.abs
import kotlin.math.sqrt

/** The curve the engine draws through five evenly spaced points (Fritsch-Carlson), for display. */
internal fun toneCurve(y: List<Float>, x: Float): Float {
    val d = List(4) { (y[it + 1] - y[it]) * 4f }
    val m = FloatArray(5) { if (it == 0) d[0] else if (it == 4) d[3] else if (d[it - 1] * d[it] <= 0f) 0f else 0.5f * (d[it - 1] + d[it]) }
    for (i in 0..3) {
        if (abs(d[i]) < 1e-6f) {
            m[i] = 0f
            m[i + 1] = 0f
            continue
        }
        val a = m[i] / d[i]
        val b = m[i + 1] / d[i]
        val s = a * a + b * b
        if (s > 9f) {
            m[i] = 3f / sqrt(s) * a * d[i]
            m[i + 1] = 3f / sqrt(s) * b * d[i]
        }
    }
    val i = (x * 4).toInt().coerceIn(0, 3)
    val u = x * 4 - i
    val u2 = u * u
    val u3 = u2 * u
    return ((2 * u3 - 3 * u2 + 1) * y[i] + (u3 - 2 * u2 + u) * 0.25f * m[i] + (-2 * u3 + 3 * u2) * y[i + 1] + (u3 - u2) * 0.25f * m[i + 1]).coerceIn(0f, 1f)
}
