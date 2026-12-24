package com.darksky.stacker.data

import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.EditKey
import com.darksky.stacker.model.HealStroke
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

/** Edits by setting name, leaving out what is at its default. Reads the numbered lists of versions 1.1 and 1.2 too. */
object EditJson {
    fun write(p: AstroEditParams): JSONObject = JSONObject().apply {
        for (k in EditKey.entries) if (p[k] != k.default) put(k.name, p[k].toDouble())
        if (p.heal.isNotEmpty()) put("heal", JSONArray().apply {
            p.heal.forEach { s -> listOf(s.x0, s.y0, s.x1, s.y1, s.radius).forEach { put(it.toDouble()) } }
        })
    }

    fun read(o: Any?): AstroEditParams? = when (o) {
        is JSONArray -> if (o.length() >= AstroEditParams.LEGACY_COUNT - 1) AstroEditParams.fromFloatArray(floats(o).copyOf(minOf(o.length(), AstroEditParams.LEGACY_COUNT))) else null
        is JSONObject -> {
            val strokes = floats(o.optJSONArray("heal") ?: JSONArray()).toList().chunked(5).filter { it.size == 5 }.map { HealStroke(it[0], it[1], it[2], it[3], it[4]) }
            AstroEditParams.of(EditKey.entries.filter { o.has(it.name) }.associate { it.name to o.optDouble(it.name).toFloat() }, strokes)
        }
        else -> null
    }

    private fun floats(a: JSONArray) = FloatArray(a.length()) { a.optDouble(it, 0.0).toFloat() }
}

/** The looks someone has saved, in one small file. */
class LookStore(dir: File) {
    private val file = File(dir, "looks.json")

    fun load(): List<Pair<String, AstroEditParams>> = runCatching {
        val a = JSONArray(file.readText())
        List(a.length()) { a.getJSONObject(it) }.mapNotNull { o -> EditJson.read(o.opt("edit"))?.let { o.getString("name") to it } }
    }.getOrDefault(emptyList())

    fun save(looks: List<Pair<String, AstroEditParams>>) {
        val a = JSONArray()
        looks.forEach { (name, edit) -> a.put(JSONObject().put("name", name).put("edit", EditJson.write(edit))) }
        val tmp = File(file.path + ".tmp")
        tmp.writeText(a.toString())
        tmp.renameTo(file)
    }
}
