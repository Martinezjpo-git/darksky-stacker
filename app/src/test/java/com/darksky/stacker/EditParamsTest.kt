package com.darksky.stacker

import com.darksky.stacker.data.EditJson
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.EditKey
import com.darksky.stacker.model.HealStroke
import com.darksky.stacker.model.Look
import com.darksky.stacker.ui.editor.toneCurve
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.io.File

class EditParamsTest {
    private val edit = AstroEditParams().with(EditKey.exposure to 1.25f, EditKey.starThin to 0.4f, EditKey.curve2 to -0.1f, EditKey.cropRight to 0.8f)
        .withHeal(listOf(HealStroke(0.1f, 0.2f, 0.3f, 0.4f, 0.005f), HealStroke(0.5f, 0.5f, 0.5f, 0.5f, 0.002f)))

    /** The two lists are matched by position at run time, so a slip here would move every dial. */
    @Test
    fun kotlinAndCppListTheSameSettings() {
        val def = listOf("src/main/cpp/edit_params.def", "app/src/main/cpp/edit_params.def").map(::File).first { it.exists() }.readText()
        val cpp = Regex("""^X\((\w+), ([-\d.]+)f,""", RegexOption.MULTILINE).findAll(def).map { it.groupValues[1] to it.groupValues[2].toFloat() }.toList()
        assertEquals(cpp, EditKey.entries.map { it.name to it.default })
    }

    @Test
    fun arraysRoundTrip() {
        val a = edit.toFloatArray()
        assertEquals(EditKey.entries.size + 10, a.size)
        assertEquals(edit, AstroEditParams.fromFloatArray(a))
    }

    @Test
    fun jsonRoundTripsAndStaysSmall() {
        val o = EditJson.write(edit)
        assertEquals(5, o.length()) // four settings and the healed strokes; defaults are left out
        assertEquals(edit, EditJson.read(JSONObject(o.toString())))
    }

    @Test
    fun editsFromOlderVersionsKeepTheirMeaning() {
        fun list(n: Int) = JSONArray().apply { for (k in EditKey.entries.take(n)) put(if (k == EditKey.exposure) 2.0 else if (k == EditKey.groundLift) 1.5 else k.default.toDouble()) }
        assertEquals(AstroEditParams().with(EditKey.exposure to 2f, EditKey.groundLift to 1.5f), EditJson.read(list(AstroEditParams.LEGACY_COUNT)))
        assertEquals(AstroEditParams().with(EditKey.exposure to 2f), EditJson.read(list(22))) // 1.1 had no foreground setting
    }

    @Test
    fun damagedNumbersFallBackToDefaults() {
        val a = edit.toFloatArray()
        a[EditKey.exposure.ordinal] = Float.NaN
        a[EditKey.contrast.ordinal] = Float.POSITIVE_INFINITY
        val p = AstroEditParams.fromFloatArray(a)
        assertEquals(0f, p[EditKey.exposure], 0f)
        assertEquals(0f, p[EditKey.contrast], 0f)
        assertNull(EditJson.read(JSONArray("[1,2,3]")))
        assertNull(EditJson.read("nonsense"))
    }

    @Test
    fun looksLeaveCropAndRepairsAlone() {
        for (look in Look.builtIn) {
            val p = look.make(AstroEditParams()).framedLike(edit)
            assertEquals(look.name, 0.8f, p[EditKey.cropRight], 0f)
            assertEquals(look.name, edit.heal, p.heal)
        }
        assertEquals(Look.builtIn.size, Look.builtIn.map { it.make(AstroEditParams()) }.toSet().size)
    }

    @Test
    fun looksDoNotSwitchAiOnOrOff() {
        assertFalse(AstroEditParams().isOn(EditKey.aiStars) || AstroEditParams().isOn(EditKey.aiNoise)) // off unless asked for
        val withAi = edit.with(EditKey.aiStars to 1f)
        for (look in Look.builtIn) {
            val made = look.make(AstroEditParams())
            assertTrue(look.name, made.lookFor(withAi).isOn(EditKey.aiStars))
            assertFalse(look.name, made.with(EditKey.aiNoise to 1f).lookFor(withAi).isOn(EditKey.aiNoise))
            assertEquals(look.name, 0.8f, made.lookFor(withAi)[EditKey.cropRight], 0f)
        }
    }

    @Test
    fun toneCurveNeverOvershoots() {
        val straight = List(5) { it * 0.25f }
        for (k in 0..20) assertEquals(k / 20f, toneCurve(straight, k / 20f), 1e-5f)
        val steep = listOf(0f, 0.02f, 0.9f, 0.92f, 1f)
        var last = -1f
        for (k in 0..200) {
            val v = toneCurve(steep, k / 200f)
            assertTrue("falls at $k", v >= last - 1e-6f)
            last = v
        }
    }
}
