package com.darksky.stacker.ui.components

import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ExpandLess
import androidx.compose.material.icons.filled.ExpandMore
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import com.darksky.stacker.ui.theme.ReadoutStyle
import kotlin.math.abs
import kotlin.math.pow
import kotlin.math.sign

/** A titled block of settings. */
@Composable
fun Section(title: String, modifier: Modifier = Modifier, hint: String? = null, content: @Composable ColumnScope.() -> Unit) {
    Surface(modifier.fillMaxWidth(), color = MaterialTheme.colorScheme.surfaceContainer, shape = MaterialTheme.shapes.medium) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(title, style = MaterialTheme.typography.titleMedium)
                if (hint != null) Text(hint, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            content()
        }
    }
}

/** One choice of several, with a line on what it is for. */
@Composable
fun ChoiceRow(title: String, detail: String, selected: Boolean, onSelect: () -> Unit) {
    Row(
        Modifier
            .fillMaxWidth()
            .selectable(selected = selected, role = Role.RadioButton, onClick = onSelect)
            .padding(vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        RadioButton(selected = selected, onClick = null)
        Spacer(Modifier.width(12.dp))
        Column {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
fun SwitchRow(title: String, detail: String?, checked: Boolean, onChange: (Boolean) -> Unit) {
    Row(
        Modifier.fillMaxWidth().toggleable(value = checked, role = Role.Switch, onValueChange = onChange),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(Modifier.weight(1f).padding(end = 12.dp)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            if (detail != null) Text(detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Switch(checked = checked, onCheckedChange = null)
    }
}

@Composable
fun Expander(label: String, open: Boolean, onToggle: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onToggle).padding(vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Text(label, Modifier.weight(1f), color = MaterialTheme.colorScheme.primary, style = MaterialTheme.typography.labelLarge)
        Icon(if (open) Icons.Default.ExpandLess else Icons.Default.ExpandMore, contentDescription = null, tint = MaterialTheme.colorScheme.primary)
    }
}

/** How slider travel maps to a value. */
enum class Curve {
    LINEAR,

    /** Fine control near the bottom, for values that matter most when small. */
    FINE_LOW,

    /** Fine control around zero, for dials that go both ways. */
    FINE_CENTER
}

private fun toSlider(v: Float, r: ClosedFloatingPointRange<Float>, c: Curve): Float = when (c) {
    Curve.LINEAR -> (v - r.start) / (r.endInclusive - r.start)
    Curve.FINE_LOW -> ((v - r.start) / (r.endInclusive - r.start)).coerceIn(0f, 1f).pow(1f / 2.5f)
    Curve.FINE_CENTER -> {
        val side = if (v < 0) -r.start else r.endInclusive
        0.5f + 0.5f * sign(v) * (abs(v) / side).coerceIn(0f, 1f).pow(1f / 1.6f)
    }
}

private fun fromSlider(t: Float, r: ClosedFloatingPointRange<Float>, c: Curve): Float = when (c) {
    Curve.LINEAR -> r.start + t * (r.endInclusive - r.start)
    Curve.FINE_LOW -> r.start + t.pow(2.5f) * (r.endInclusive - r.start)
    Curve.FINE_CENTER -> {
        val u = (t - 0.5f) * 2f
        val side = if (u < 0) -r.start else r.endInclusive
        if (abs(u) < 0.02f) 0f else sign(u) * abs(u).pow(1.6f) * side
    }
}

/**
 * A labelled slider. The value turns gold when it differs from [default]; double-tapping the label puts it back.
 */
@Composable
fun Dial(
    label: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    text: String,
    default: Float? = null,
    curve: Curve = Curve.LINEAR,
    onFinished: () -> Unit = {},
    onChange: (Float) -> Unit
) {
    val change by rememberUpdatedState(onChange)
    val finished by rememberUpdatedState(onFinished)
    val changed = default != null && abs(value - default) > (range.endInclusive - range.start) * 0.0005f
    Column(Modifier.fillMaxWidth()) {
        Row(
            Modifier
                .fillMaxWidth()
                .heightIn(min = 28.dp)
                .pointerInput(default) {
                    detectTapGestures(onDoubleTap = {
                        if (default != null) {
                            change(default)
                            finished()
                        }
                    })
                },
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(label, Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium)
            Text(text, style = ReadoutStyle, color = if (changed) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Slider(
            value = toSlider(value.coerceIn(range.start, range.endInclusive), range, curve),
            onValueChange = { onChange(fromSlider(it, range, curve)) },
            onValueChangeFinished = onFinished,
            modifier = Modifier.height(32.dp)
        )
    }
}

/** A small number with its name underneath. */
@Composable
fun Stat(value: String, label: String, modifier: Modifier = Modifier) {
    Column(modifier) {
        Text(value, style = ReadoutStyle.copy(fontSize = MaterialTheme.typography.titleMedium.fontSize))
        Text(label, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}
