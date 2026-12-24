package com.darksky.stacker.ui.editor

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import com.darksky.stacker.model.AstroEditParams
import com.darksky.stacker.model.EditKey
import com.darksky.stacker.model.EditKey.*
import com.darksky.stacker.model.Look
import com.darksky.stacker.ui.components.Curve
import com.darksky.stacker.ui.components.Dial
import com.darksky.stacker.ui.components.Expander
import com.darksky.stacker.ui.components.SwitchRow
import kotlin.math.pow
import kotlin.math.roundToInt

/** Undo history. Dragging a dial changes [now] continuously; [commit] marks the end of one edit. */
@Stable
class EditHistory(start: AstroEditParams) {
    var now by mutableStateOf(start)
    private var past by mutableStateOf(listOf(start))
    private var future by mutableStateOf(emptyList<AstroEditParams>())
    val canUndo: Boolean get() = past.size > 1
    val canRedo: Boolean get() = future.isNotEmpty()

    fun commit() {
        if (past.last() == now) return
        past = (past + now).takeLast(80)
        future = emptyList()
    }

    fun apply(p: AstroEditParams) {
        now = p
        commit()
    }

    fun undo() {
        if (!canUndo) return
        future = future + past.last()
        past = past.dropLast(1)
        now = past.last()
    }

    fun redo() {
        val next = future.lastOrNull() ?: return
        future = future.dropLast(1)
        past = past + next
        now = next
    }
}

enum class Tool(val label: String) {
    LOOKS("Looks"), STARS("Stars"), LIGHT("Light"), CURVES("Curves"), COLOUR("Colour"), SKY("Sky"),
    NOISE("Noise"), GROUND("Ground"), REPAIR("Repair"), CROP("Crop")
}

/** Shows part of the picture on its own while editing. Never saved with the edit. */
enum class LayerView(val label: String, val value: Float) { ALL("Everything", 0f), STARLESS("Without stars", 1f), STARS("Stars only", 2f) }

class EditorActions(
    val history: EditHistory,
    val auto: AstroEditParams,
    val starCount: Int,
    /** The AI options can be offered */
    val hasAi: Boolean,
    /** The picture is taking a moment to catch up with the settings */
    val working: Boolean,
    val histogram: IntArray,
    val savedLooks: List<Pair<String, AstroEditParams>>,
    val layer: LayerView,
    val onLayer: (LayerView) -> Unit,
    val touch: Touch,
    val onTouch: (Touch) -> Unit,
    val healRadius: Float,
    val onHealRadius: (Float) -> Unit,
    val aspect: Float?,
    val onAspect: (Float?) -> Unit,
    val onBalanceFromStars: () -> Unit,
    val onSaveLook: () -> Unit,
    val onDeleteLook: (String) -> Unit,
    val onCompare: (Boolean) -> Unit
)

private class DialSpec(val key: EditKey, val label: String, val range: ClosedFloatingPointRange<Float>, val curve: Curve = Curve.LINEAR, val format: (Float) -> String = ::percent)

private fun percent(v: Float) = "${(v * 100).roundToInt()}%"
private fun signed(v: Float) = "%+.2f".format(v)
private fun stops(v: Float) = "%+.2f EV".format(v)
private fun signedDial(key: EditKey, label: String, limit: Float = 1f) = DialSpec(key, label, -limit..limit, Curve.FINE_CENTER, ::signed)
private fun share(key: EditKey, label: String) = DialSpec(key, label, 0f..1f)

private val starDials = listOf(
    share(starThin, "Hide faint stars"),
    share(starReduction, "Make stars smaller"),
    share(starHalo, "Remove glow around bright stars"),
    share(starAmount, "Strength of all stars"),
    DialSpec(starBrightness, "Star brightness", -2f..2f, Curve.FINE_CENTER, ::stops)
)
private val starShapeDials = listOf(
    share(starRound, "Round off trailed stars"),
    share(deconvStrength, "Sharpen stars"),
    DialSpec(deconvRadius, "Star blur to undo", 0.6f..6f, Curve.FINE_LOW) { "%.1f px".format(it) },
    DialSpec(deconvIterations, "Sharpening passes", 0f..12f) { "${it.roundToInt()}" },
    share(deconvEllipticity, "Trail correction").let { DialSpec(it.key, it.label, 0f..0.85f) },
    DialSpec(deconvAngleDeg, "Trail direction", 0f..180f) { "${it.roundToInt()}°" }
)
private val starColourDials = listOf(
    DialSpec(starSaturation, "Star colour", 0f..3f),
    share(starColour, "Put colour back into white stars"),
    share(defringe, "Remove purple and blue fringes")
)
private val starEffectDials = listOf(
    share(starGlow, "Glow on the brightest stars"),
    share(starSpikes, "Diffraction spikes"),
    share(spikeLength, "Spike length"),
    DialSpec(spikeAngle, "Spike angle", 0f..90f) { "${it.roundToInt()}°" }
)
private val hyperbolicDials = listOf(
    DialSpec(ghsShape, "Where the stretch bites", -1f..12f, Curve.LINEAR, { "%.1f".format(it) }),
    DialSpec(ghsFocus, "Brightness it centres on", 0f..4f, Curve.FINE_LOW) { "%.2f × sky".format(it) }
)
private val lightDials = listOf(
    DialSpec(exposure, "Exposure", -3f..4f, Curve.FINE_CENTER, ::stops),
    DialSpec(blackPoint, "Black point", 0f..0.1f, Curve.FINE_LOW) { "%.2f%%".format(it * 100) },
    DialSpec(whitePoint, "White point", 0.2f..1f),
    signedDial(shadows, "Shadows"),
    signedDial(highlights, "Highlights"),
    DialSpec(midtoneGamma, "Midtones", 0.35f..2.5f) { "%.2f".format(it) },
    DialSpec(contrast, "Contrast", -0.5f..0.8f, Curve.FINE_CENTER, ::signed),
    share(highlightProtect, "Protect bright stars"),
    signedDial(vignette, "Darken or lighten corners")
)
private val skyDials = listOf(
    share(lightPollution, "Remove light pollution"),
    share(lpGridSmoothness, "Smoothness of removal"),
    share(nebulaHazeBoost, "Lift the Milky Way"),
    signedDial(structure, "Structure"),
    share(darkLanes, "Deepen dust lanes"),
    share(coreRecover, "Tame the bright core"),
    share(redNebula, "Bring out red nebulae"),
    signedDial(fineDetail, "Fine detail")
)
private val colourDials = listOf(
    signedDial(temperature, "Temperature"),
    signedDial(tint, "Tint"),
    DialSpec(saturation, "Saturation", 0f..2.5f),
    signedDial(vibrance, "Vibrance"),
    share(scnrGreen, "Remove green cast")
)
private val noiseDials = listOf(
    share(chromaDenoise, "Colour noise"),
    share(lumaDenoise, "Grain"),
    share(banding, "Stripes across the picture")
)
private val groundDials = listOf(
    DialSpec(groundLift, "Brightness", -2f..4f, Curve.FINE_CENTER, ::stops),
    signedDial(groundContrast, "Contrast"),
    signedDial(groundWarmth, "Warmth"),
    DialSpec(groundSaturation, "Saturation", 0f..2.5f),
    share(groundDetail, "Texture"),
    share(groundDenoise, "Extra noise removal")
)

private class HueBand(val name: String, val swatch: Color, val hue: EditKey, val sat: EditKey, val lum: EditKey)

private val hueBands = listOf(
    HueBand("Reds", Color(0xFFE0483C), hueRed, satRed, lumRed),
    HueBand("Yellows", Color(0xFFE3C23C), hueYellow, satYellow, lumYellow),
    HueBand("Greens", Color(0xFF4CB45A), hueGreen, satGreen, lumGreen),
    HueBand("Cyans", Color(0xFF45BFC4), hueCyan, satCyan, lumCyan),
    HueBand("Blues", Color(0xFF4A72E0), hueBlue, satBlue, lumBlue),
    HueBand("Magentas", Color(0xFFC44BB4), hueMagenta, satMagenta, lumMagenta)
)

@Composable
fun EditPanel(tool: Tool, onTool: (Tool) -> Unit, hasGround: Boolean, a: EditorActions, modifier: Modifier) {
    val tools = remember(hasGround) { Tool.entries.filter { it != Tool.GROUND || hasGround } }
    Surface(modifier, color = MaterialTheme.colorScheme.surfaceContainerLow) {
        Column {
            ScrollableTabRow(selectedTabIndex = tools.indexOf(tool).coerceAtLeast(0), edgePadding = 8.dp, containerColor = Color.Transparent) {
                tools.forEach { t -> Tab(selected = tool == t, onClick = { onTool(t) }, text = { Text(t.label) }) }
            }
            // key: each tool starts at its own top instead of inheriting the last one's scroll position
            key(tool) {
                Column(
                    Modifier.fillMaxWidth().weight(1f).verticalScroll(rememberScrollState()).padding(horizontal = 20.dp, vertical = 12.dp).navigationBarsPadding(),
                    verticalArrangement = Arrangement.spacedBy(4.dp)
                ) {
                    when (tool) {
                        Tool.LOOKS -> LooksTool(a)
                        Tool.STARS -> StarsTool(a)
                        Tool.LIGHT -> LightTool(a)
                        Tool.CURVES -> CurvesTool(a)
                        Tool.COLOUR -> ColourTool(a)
                        Tool.SKY -> Dials(skyDials, a)
                        Tool.NOISE -> {
                            Dials(noiseDials, a)
                            AiSwitch(aiNoise, "Use AI for the sky", "Colour noise and Grain then set how much of the noise it finds is removed. The foreground keeps the usual method.", a)
                            Toggle(hotPixels, "Remove hot pixels", "Single red, green or blue dots", a)
                            Note("Double-tap the picture to see real pixels while you set these.")
                        }
                        Tool.GROUND -> Dials(groundDials, a)
                        Tool.REPAIR -> RepairTool(a)
                        Tool.CROP -> CropTool(a)
                    }
                }
            }
        }
    }
}

@Composable
private fun Dials(specs: List<DialSpec>, a: EditorActions) {
    val h = a.history
    specs.forEach { d ->
        val v = h.now[d.key]
        Dial(d.label, v, d.range, d.format(v), default = a.auto[d.key], curve = d.curve, onFinished = h::commit) { h.now = h.now.with(d.key to it) }
    }
}

@Composable
private fun Toggle(key: EditKey, title: String, detail: String?, a: EditorActions) =
    SwitchRow(title, detail, a.history.now.isOn(key)) { a.history.apply(a.history.now.with(key to if (it) 1f else 0f)) }

/** The neural network is always a choice, never a requirement: without its file the switch is simply not there. */
@Composable
private fun AiSwitch(key: EditKey, title: String, detail: String, a: EditorActions) {
    if (!a.hasAi) return
    Toggle(key, title, detail, a)
    if (a.history.now.isOn(key)) {
        if (a.working) LinearProgressIndicator(Modifier.fillMaxWidth().padding(vertical = 4.dp))
        Note("Runs on this phone, without internet. Slower, most of all when exporting.")
    }
}

@Composable
private fun Note(text: String) = Text(text, Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)

@Composable
private fun Chips(content: @Composable RowScope.() -> Unit) = Row(
    Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
    horizontalArrangement = Arrangement.spacedBy(8.dp),
    verticalAlignment = Alignment.CenterVertically,
    content = content
)

@Composable
private fun More(label: String, content: @Composable () -> Unit) {
    var open by remember { mutableStateOf(false) }
    Expander(label, open) { open = !open }
    if (open) content()
}

@Composable
private fun LooksTool(a: EditorActions) {
    val h = a.history
    fun use(p: AstroEditParams) = h.apply(p.lookFor(h.now))
    Chips { HoldButton("Hold to compare", a.onCompare) }
    Look.builtIn.chunked(2).forEach { pair ->
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            pair.forEach { look ->
                val made = remember(a.auto) { look.make(a.auto) }
                LookButton(look.name, h.now == made.lookFor(h.now), Modifier.weight(1f)) { use(made) }
            }
        }
    }
    Text("Your looks", Modifier.padding(top = 12.dp), style = MaterialTheme.typography.titleSmall)
    a.savedLooks.forEach { (name, edit) ->
        Row(verticalAlignment = Alignment.CenterVertically) {
            LookButton(name, h.now == edit.lookFor(h.now), Modifier.weight(1f)) { use(edit) }
            TextButton(onClick = { a.onDeleteLook(name) }) { Text("Delete") }
        }
    }
    OutlinedButton(onClick = a.onSaveLook) { Text("Save this look") }
    Note("Saved looks appear in every project. Crop and repairs stay with the picture.")
}

@Composable
private fun LookButton(name: String, selected: Boolean, modifier: Modifier, onClick: () -> Unit) {
    val colours = MaterialTheme.colorScheme
    Surface(onClick = onClick, modifier = modifier.heightIn(min = 48.dp), shape = MaterialTheme.shapes.small, color = if (selected) colours.secondaryContainer else colours.surfaceContainerHigh) {
        Box(contentAlignment = Alignment.CenterStart) { Text(name, Modifier.padding(horizontal = 14.dp, vertical = 12.dp), style = MaterialTheme.typography.labelLarge) }
    }
}

@Composable
private fun StarsTool(a: EditorActions) {
    Chips { LayerView.entries.forEach { v -> FilterChip(selected = a.layer == v, onClick = { a.onLayer(v) }, label = { Text(v.label) }) } }
    if (a.starCount > 0) {
        val shown = if (a.history.now[starAmount] < 0.005f) 0 else a.starCount.toDouble().pow(1.0 - a.history.now[starThin] * 0.85).roundToInt().coerceAtLeast(1)
        Note("Showing %,d of %,d stars".format(shown, a.starCount))
    }
    Dials(starDials, a)
    AiSwitch(aiStars, "Find stars with AI", "Keeps more detail in nebulae. In plain, crowded skies the usual method is cleaner. The dials work the same.", a)
    More("Shape and sharpness") { Dials(starShapeDials, a) }
    More("Colour") { Dials(starColourDials, a) }
    More("Glow and spikes") { Dials(starEffectDials, a) }
}

@Composable
private fun LightTool(a: EditorActions) {
    val h = a.history
    Dials(listOf(DialSpec(asinhStretch, "Stretch", 0f..100f, Curve.FINE_LOW) { "%.1f".format(it) }), a)
    Chips {
        listOf(0f to "Arcsinh", 1f to "Hyperbolic").forEach { (v, name) ->
            FilterChip(selected = h.now[stretchType] == v, onClick = { h.apply(h.now.with(stretchType to v)) }, label = { Text(name) })
        }
    }
    if (h.now.isOn(stretchType)) Dials(hyperbolicDials, a)
    Dials(lightDials, a)
    Note("Double-tap a dial's name to put it back to automatic.")
}

@Composable
private fun CurvesTool(a: EditorActions) {
    val h = a.history
    var channel by remember { mutableIntStateOf(0) }
    val names = listOf("All" to curve0, "Red" to redCurve0, "Green" to greenCurve0, "Blue" to blueCurve0)
    val keys = List(5) { EditKey.entries[names[channel].second.ordinal + it] }
    Chips {
        names.forEachIndexed { i, (name, _) -> FilterChip(selected = channel == i, onClick = { channel = i }, label = { Text(name) }) }
        TextButton(onClick = { h.apply(h.now.with(*keys.map { it to 0f }.toTypedArray())) }, enabled = keys.any { h.now[it] != 0f }) { Text("Reset") }
    }
    val line = listOf(MaterialTheme.colorScheme.onSurface, Color(0xFFE5705C), Color(0xFF6FBF84), Color(0xFF6E9FE0))[channel]
    CurveEditor(keys.map { h.now[it] }, a.histogram, line, onFinished = h::commit) { i, v -> h.now = h.now.with(keys[i] to v) }
}

/** Five points at fixed brightnesses, dragged up and down. */
@Composable
private fun CurveEditor(offsets: List<Float>, histogram: IntArray, line: Color, onFinished: () -> Unit, onChange: (Int, Float) -> Unit) {
    val change by rememberUpdatedState(onChange)
    val finished by rememberUpdatedState(onFinished)
    val current by rememberUpdatedState(offsets)
    val grid = MaterialTheme.colorScheme.outlineVariant
    Canvas(
        Modifier
            .fillMaxWidth()
            .height(200.dp)
            .background(MaterialTheme.colorScheme.surfaceContainerLowest, MaterialTheme.shapes.small)
            .pointerInput(Unit) {
                awaitEachGesture {
                    val down = awaitFirstDown()
                    val i = (down.position.x / size.width * 4).roundToInt().coerceIn(0, 4)
                    val start = current[i]
                    while (true) {
                        val event = awaitPointerEvent()
                        val p = event.changes.first()
                        val base = i * 0.25f
                        change(i, (start - (p.position.y - down.position.y) / size.height).coerceIn(-base, 1f - base))
                        p.consume()
                        if (!p.pressed) break
                    }
                    finished()
                }
            }
    ) {
        for (k in 1..3) {
            drawLine(grid, Offset(size.width * k / 4, 0f), Offset(size.width * k / 4, size.height), strokeWidth = 1f)
            drawLine(grid, Offset(0f, size.height * k / 4), Offset(size.width, size.height * k / 4), strokeWidth = 1f)
        }
        drawHistogram(histogram, 0.45f)
        val y = List(5) { (it * 0.25f + offsets[it]).coerceIn(0f, 1f) }
        val path = Path()
        for (k in 0..64) {
            val x = k / 64f
            val py = size.height * (1f - toneCurve(y, x))
            if (k == 0) path.moveTo(0f, py) else path.lineTo(size.width * x, py)
        }
        drawPath(path, line, style = Stroke(2.dp.toPx()))
        for (k in 0..4) drawCircle(line, radius = 6.dp.toPx(), center = Offset((size.width * k / 4).coerceIn(6.dp.toPx(), size.width - 6.dp.toPx()), size.height * (1f - y[k])))
    }
}

@Composable
private fun ColourTool(a: EditorActions) {
    val h = a.history
    Chips {
        OutlinedButton(onClick = a.onBalanceFromStars) { Text("White from stars") }
        FilterChip(selected = a.touch == Touch.PICK_GREY, onClick = { a.onTouch(if (a.touch == Touch.PICK_GREY) Touch.LOOK else Touch.PICK_GREY) }, label = { Text("Pick a grey point") })
        if (h.now[wbRed] != 1f || h.now[wbBlue] != 1f) TextButton(onClick = { h.apply(h.now.with(wbRed to 1f, wbBlue to 1f)) }) { Text("Reset white") }
    }
    if (a.touch == Touch.PICK_GREY) Note("Tap a patch of sky that should have no colour.")
    Dials(colourDials, a)
    Toggle(autoNeutralizeBg, "Neutral sky background", "Balances red, green and blue in the darkest sky", a)
    More("Colour mixer") {
        var band by remember { mutableIntStateOf(0) }
        Row(Modifier.fillMaxWidth().padding(vertical = 4.dp), horizontalArrangement = Arrangement.SpaceBetween) {
            hueBands.forEachIndexed { i, b ->
                Box(
                    Modifier
                        .size(44.dp)
                        .clickable { band = i }
                        .semantics { contentDescription = b.name },
                    contentAlignment = Alignment.Center
                ) {
                    Box(
                        Modifier
                            .size(if (band == i) 34.dp else 26.dp)
                            .background(b.swatch, CircleShape)
                            .border(if (band == i) 2.dp else 0.dp, if (band == i) MaterialTheme.colorScheme.onSurface else Color.Transparent, CircleShape)
                    )
                }
            }
        }
        val b = hueBands[band]
        Text(b.name, style = MaterialTheme.typography.titleSmall)
        Dials(listOf(signedDial(b.hue, "Hue"), signedDial(b.sat, "Saturation"), signedDial(b.lum, "Brightness")), a)
    }
    More("Colour grading") {
        Dials(
            listOf(
                share(shadowTint, "Colour the shadows"), DialSpec(shadowHue, "Shadow colour", 0f..360f, format = ::hueName),
                share(lightTint, "Colour the highlights"), DialSpec(lightHue, "Highlight colour", 0f..360f, format = ::hueName)
            ), a
        )
    }
}

private fun hueName(v: Float): String =
    listOf("Red", "Orange", "Yellow", "Lime", "Green", "Mint", "Cyan", "Azure", "Blue", "Violet", "Magenta", "Rose")[((v / 30f).roundToInt() % 12 + 12) % 12]

@Composable
private fun RepairTool(a: EditorActions) {
    val h = a.history
    val on = a.touch == Touch.HEAL
    Chips {
        FilterChip(selected = on, onClick = { a.onTouch(if (on) Touch.LOOK else Touch.HEAL) }, label = { Text("Erase with a finger") })
        if (h.now.heal.isNotEmpty()) {
            TextButton(onClick = { h.apply(h.now.withHeal(h.now.heal.dropLast(1))) }) { Text("Undo last") }
            TextButton(onClick = { h.apply(h.now.withHeal(emptyList())) }) { Text("Clear all") }
        }
    }
    Note(if (on) "Tap a spot, or drag along a satellite or plane trail. Two fingers move and zoom the picture." else "Removes satellites, planes, dust spots and lens flare.")
    Dial("Brush size", a.healRadius, 0.0005f..0.015f, "%.1f%%".format(a.healRadius * 200), curve = Curve.FINE_LOW) { a.onHealRadius(it) }
    Dials(listOf(signedDial(vignetteFix, "Even out dark corners")), a)
}

private val aspects = listOf("Free" to null, "1:1" to 1f, "4:5" to 0.8f, "5:4" to 1.25f, "3:2" to 1.5f, "2:3" to 2f / 3f, "16:9" to 16f / 9f, "9:16" to 9f / 16f, "21:9" to 21f / 9f)

@Composable
private fun CropTool(a: EditorActions) {
    val h = a.history
    fun flip(key: EditKey) = h.apply(h.now.with(key to 1f - h.now[key]))
    Chips { aspects.forEach { (name, v) -> FilterChip(selected = a.aspect == v, onClick = { a.onAspect(v) }, label = { Text(name) }) } }
    Dials(listOf(DialSpec(straighten, "Straighten", -20f..20f, Curve.FINE_CENTER) { "%+.1f°".format(it) }), a)
    Chips {
        OutlinedButton(onClick = { h.apply(h.now.with(rotate90 to ((h.now[rotate90].roundToInt() + 1) % 4).toFloat(), cropLeft to 0f, cropTop to 0f, cropRight to 1f, cropBottom to 1f)) }) { Text("Turn") }
        OutlinedButton(onClick = { flip(flipH) }) { Text("Mirror") }
        OutlinedButton(onClick = { flip(flipV) }) { Text("Flip") }
        TextButton(onClick = { h.apply(h.now.framedLike(AstroEditParams().withHeal(h.now.heal))) }) { Text("Reset") }
    }
}

@Composable
private fun HoldButton(label: String, onHold: (Boolean) -> Unit) {
    val hold by rememberUpdatedState(onHold)
    Surface(
        Modifier.pointerInput(Unit) {
            detectTapGestures(onPress = {
                hold(true)
                tryAwaitRelease()
                hold(false)
            })
        },
        color = MaterialTheme.colorScheme.secondaryContainer,
        shape = MaterialTheme.shapes.small
    ) { Text(label, Modifier.padding(horizontal = 12.dp, vertical = 10.dp), style = MaterialTheme.typography.labelLarge) }
}
