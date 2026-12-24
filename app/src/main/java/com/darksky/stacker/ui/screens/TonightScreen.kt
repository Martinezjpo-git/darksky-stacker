package com.darksky.stacker.ui.screens

import android.Manifest
import android.graphics.Paint
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.darksky.stacker.skymap.*
import com.darksky.stacker.ui.components.Curve
import com.darksky.stacker.ui.components.Dial
import com.darksky.stacker.ui.components.Section
import com.darksky.stacker.ui.components.Stat
import com.darksky.stacker.ui.theme.ReadoutStyle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.time.Instant
import java.time.LocalDate
import java.time.LocalTime
import java.time.ZoneId
import java.time.format.DateTimeFormatter
import java.time.format.FormatStyle
import kotlin.math.roundToInt

private fun clock(ms: Long): String =
    Instant.ofEpochMilli(ms).atZone(ZoneId.systemDefault()).format(DateTimeFormatter.ofLocalizedTime(FormatStyle.SHORT))

private fun noonOf(day: LocalDate): Long = day.atTime(LocalTime.NOON).atZone(ZoneId.systemDefault()).toInstant().toEpochMilli()

/** Before mid-morning "tonight" still means the night that is ending. */
private fun tonight(): LocalDate = LocalDate.now().let { if (LocalTime.now().hour < 9) it.minusDays(1) else it }

private fun compass(az: Double): String =
    listOf("north", "north-east", "east", "south-east", "south", "south-west", "west", "north-west")[((az + 22.5) / 45).toInt() % 8]

@Composable
fun TonightScreen() {
    val context = LocalContext.current
    val place by SkyLocation.place.collectAsState()
    var dayOffset by rememberSaveable { mutableIntStateOf(0) }
    val first = remember { tonight() }
    val askLocation = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { SkyLocation.refresh(context) }

    LaunchedEffect(Unit) {
        SkyLocation.load(context)
        SkyLocation.refresh(context)
    }

    val nights by produceState<List<NightPlan>?>(null, place) {
        value = withContext(Dispatchers.Default) { (0L..13L).map { NightPlanner.plan(noonOf(first.plusDays(it)), place.latitudeDeg, place.longitudeDeg) } }
    }
    val plan = nights?.getOrNull(dayOffset)
    // Out of season, say when the core comes back
    val next by produceState<Pair<LocalDate, NightPlan>?>(null, nights) {
        val fortnight = nights ?: return@produceState
        if (fortnight.any { (it.coreWindow?.minutes ?: 0) >= 30 }) return@produceState
        value = withContext(Dispatchers.Default) {
            (14L..200L).firstNotNullOfOrNull { d ->
                val p = NightPlanner.plan(noonOf(first.plusDays(d)), place.latitudeDeg, place.longitudeDeg)
                if ((p.coreWindow?.minutes ?: 0) >= 30) first.plusDays(d) to p else null
            }
        }
    }

    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for (d in 0..13) {
                val day = first.plusDays(d.toLong())
                val good = (nights?.getOrNull(d)?.coreWindow?.minutes ?: 0) >= 30
                FilterChip(
                    selected = dayOffset == d,
                    onClick = { dayOffset = d },
                    label = { Text(if (d == 0) "Tonight" else day.format(DateTimeFormatter.ofPattern("EEE d")) + if (good) " ★" else "") }
                )
            }
        }

        if (plan == null) {
            Box(Modifier.fillMaxWidth().height(240.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator() }
        } else {
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(headline(plan), style = MaterialTheme.typography.headlineSmall)
                Text(detail(plan, next), style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            NightChart(plan, Modifier.fillMaxWidth().height(200.dp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                Stat(plan.sunsetMs?.let(::clock) ?: "–", "sunset")
                Stat(plan.astroDark?.let { clock(it.startMs) } ?: "never", "fully dark")
                Stat(plan.astroDark?.let { clock(it.endMs) } ?: "never", "first light")
                Stat("${(plan.moonIlluminated * 100).roundToInt()}%", if (plan.moonWaxing) "moon, waxing" else "moon, waning")
            }
        }

        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(
                if (place.measured) "For ${"%.2f".format(place.latitudeDeg)}, ${"%.2f".format(place.longitudeDeg)}" else "For Brisbane. Allow location for your own sky.",
                Modifier.weight(1f),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            TextButton(onClick = { askLocation.launch(arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION)) }) { Text("Update location") }
        }

        ShutterCard()
    }
}

private fun headline(p: NightPlan): String {
    val w = p.coreWindow
    return when {
        w != null -> "Milky Way core from ${clock(w.startMs)} to ${clock(w.endMs)}"
        p.astroDark == null -> "It does not get fully dark"
        else -> "No Milky Way core this night"
    }
}

private fun detail(p: NightPlan, next: Pair<LocalDate, NightPlan>?): String {
    val best = p.coreBestMs
    if (best != null && p.coreBestAlt != null && p.coreBestAz != null) {
        return "Highest at ${clock(best)}: ${p.coreBestAlt.roundToInt()}° up in the ${compass(p.coreBestAz)}."
    }
    val dark = p.samples.filter { it.sunAlt < -18 }
    val why = when {
        dark.isEmpty() -> "The Sun stays too close to the horizon all night."
        dark.none { it.coreAlt >= 10 } -> "The core is too close to the Sun, or below the horizon, while it is dark."
        else -> "The core is up, but so is a ${(p.moonIlluminated * 100).roundToInt()}% Moon."
    }
    val (day, plan) = next ?: return why
    return "$why It returns around ${day.format(DateTimeFormatter.ofPattern("d MMMM"))}, from ${plan.coreWindow?.let { clock(it.startMs) }}."
}

/** The night at a glance: how dark the sky is, and how high the core and the Moon stand. */
@Composable
private fun NightChart(plan: NightPlan, modifier: Modifier) {
    val gold = MaterialTheme.colorScheme.primary
    val steel = MaterialTheme.colorScheme.secondary
    val text = MaterialTheme.colorScheme.onSurfaceVariant
    val from = (plan.sunsetMs ?: plan.samples.first().timeMs) - 3_600_000L
    val to = (plan.sunriseMs ?: plan.samples.last().timeMs) + 3_600_000L
    val shown = remember(plan) { plan.samples.filter { it.timeMs in from..to } }
    val label = remember { Paint(Paint.ANTI_ALIAS_FLAG) }
    Canvas(modifier) {
        if (shown.size < 2) return@Canvas
        val foot = 22.dp.toPx()
        val h = size.height - foot
        fun x(t: Long) = (t - from).toFloat() / (to - from) * size.width
        fun y(alt: Double) = (h * (1 - alt / 90.0)).toFloat()
        val step = size.width / shown.size + 1f
        for (s in shown) {
            val light = ((s.sunAlt + 18) / 18).coerceIn(0.0, 1.0).toFloat()
            drawRect(lerp(Color(0xFF0B0F1C), Color(0xFF5A7796), light), Offset(x(s.timeMs), 0f), Size(step, h))
        }
        plan.coreWindow?.let { drawRect(gold.copy(alpha = 0.16f), Offset(x(it.startMs), 0f), Size(x(it.endMs) - x(it.startMs), h)) }
        fun curve(alt: (NightSample) -> Double, colour: Color, width: Float) {
            val path = Path()
            var down = true
            for (s in shown) {
                val a = alt(s)
                if (a < 0) {
                    down = true
                    continue
                }
                if (down) path.moveTo(x(s.timeMs), y(a)) else path.lineTo(x(s.timeMs), y(a))
                down = false
            }
            drawPath(path, colour, style = Stroke(width))
        }
        curve({ it.moonAlt }, steel, 1.5.dp.toPx())
        curve({ it.coreAlt }, gold, 3.dp.toPx())

        label.textSize = 11.sp.toPx()
        label.color = text.toArgb()
        val canvas = drawContext.canvas.nativeCanvas
        // A label every three hours, on the hour
        val zone = ZoneId.systemDefault()
        var tick = Instant.ofEpochMilli(from).atZone(zone).withMinute(0).withSecond(0).withNano(0).plusHours(1)
        while (tick.toInstant().toEpochMilli() < to) {
            if (tick.hour % 3 == 0) {
                val tx = x(tick.toInstant().toEpochMilli())
                drawLine(Color.White.copy(alpha = 0.12f), Offset(tx, 0f), Offset(tx, h), 1f)
                val s = "%02d:00".format(tick.hour)
                canvas.drawText(s, (tx - label.measureText(s) / 2).coerceIn(0f, size.width - label.measureText(s)), size.height - 6.dp.toPx(), label)
            }
            tick = tick.plusHours(1)
        }
        // Names sit on the curves themselves, so there is no legend to decode
        fun name(s: String, colour: Color, alt: (NightSample) -> Double) {
            val top = shown.maxByOrNull(alt)?.takeIf { alt(it) > 4 } ?: return
            label.color = colour.toArgb()
            val w = label.measureText(s)
            canvas.drawText(s, (x(top.timeMs) - w / 2).coerceIn(4f, size.width - w - 4f), (y(alt(top)) - 6.dp.toPx()).coerceAtLeast(14.dp.toPx()), label)
        }
        name("Moon", steel) { it.moonAlt }
        name("Galactic core", gold) { it.coreAlt }
    }
}

private enum class SensorSize(val label: String, val widthMm: Double, val crop: Double) {
    FULL_FRAME("Full frame", 35.9, 1.0),
    APS_C("APS-C", 23.5, 1.53),
    MICRO_43("Four Thirds", 17.3, 2.0)
}

/** How long the shutter can stay open before the stars stretch. */
@Composable
private fun ShutterCard() {
    var focal by rememberSaveable { mutableFloatStateOf(24f) }
    var aperture by rememberSaveable { mutableFloatStateOf(2.8f) }
    var megapixels by rememberSaveable { mutableFloatStateOf(42f) }
    var sensor by rememberSaveable { mutableStateOf(SensorSize.FULL_FRAME) }
    val pitch = ShutterRule.pixelPitchUm(sensor.widthMm, megapixels.toDouble())
    val npf = ShutterRule.npfSeconds(focal.toDouble(), aperture.toDouble(), pitch, NightPlanner.CORE_DEC)
    Section("Longest exposure", hint = "Without visible star trails, pointed at the Milky Way core") {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            Stat("%.1f s".format(npf), "pin-sharp at 100%")
            Stat("%.1f s".format(npf * 2), "fine for sharing")
            Stat("%.0f s".format(ShutterRule.rule500Seconds(focal.toDouble(), sensor.crop)), "old 500 rule")
        }
        Column {
            Dial("Focal length", focal, 8f..200f, "${focal.roundToInt()} mm", curve = Curve.FINE_LOW) { focal = it.roundToInt().toFloat() }
            Dial("Aperture", aperture, 1.2f..5.6f, "f/%.1f".format(aperture)) { aperture = (it * 10).roundToInt() / 10f }
            Dial("Megapixels", megapixels, 10f..102f, "${megapixels.roundToInt()}") { megapixels = it.roundToInt().toFloat() }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            SensorSize.entries.forEach { s -> FilterChip(selected = sensor == s, onClick = { sensor = s }, label = { Text(s.label) }) }
        }
        Text("NPF rule, pixel size %.1f µm".format(pitch), style = ReadoutStyle.copy(fontSize = 11.sp), color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}
