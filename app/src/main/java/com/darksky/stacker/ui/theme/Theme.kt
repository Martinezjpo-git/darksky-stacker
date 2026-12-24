package com.darksky.stacker.ui.theme

import android.graphics.ColorMatrixColorFilter
import android.graphics.RenderEffect
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asComposeRenderEffect
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// Ink-dark neutrals so a photo is the brightest thing on screen, with one accent: the warm gold of the
// galactic core. Steel blue is reserved for data, green and clay for kept and discarded.
private val NightColors = darkColorScheme(
    primary = Color(0xFFE9B872),
    onPrimary = Color(0xFF241703),
    primaryContainer = Color(0xFF38290F),
    onPrimaryContainer = Color(0xFFF7DFB8),
    secondary = Color(0xFF9DB8C7),
    onSecondary = Color(0xFF0E1A21),
    secondaryContainer = Color(0xFF26323A),
    onSecondaryContainer = Color(0xFFD5E4EC),
    tertiary = Color(0xFF8CC9A1),
    onTertiary = Color(0xFF07200F),
    tertiaryContainer = Color(0xFF1B3524),
    onTertiaryContainer = Color(0xFFC6EBD2),
    error = Color(0xFFEE8E78),
    onError = Color(0xFF2E0A03),
    errorContainer = Color(0xFF46190F),
    onErrorContainer = Color(0xFFFBD3C8),
    background = Color(0xFF0A0B0E),
    onBackground = Color(0xFFECE8E1),
    surface = Color(0xFF0A0B0E),
    onSurface = Color(0xFFECE8E1),
    surfaceVariant = Color(0xFF21242B),
    onSurfaceVariant = Color(0xFFA5A8AF),
    surfaceContainerLowest = Color(0xFF060709),
    surfaceContainerLow = Color(0xFF101216),
    surfaceContainer = Color(0xFF14161B),
    surfaceContainerHigh = Color(0xFF1B1E24),
    surfaceContainerHighest = Color(0xFF23262D),
    outline = Color(0xFF4A4E58),
    outlineVariant = Color(0xFF2A2D35)
)

// Dark-adapted eyes keep their sensitivity only under deep red. Used for dialogs and menus, which Android
// draws in windows of their own; everything else is also passed through the filter below.
private val RedColors = darkColorScheme(
    primary = Color(0xFFD92B1F),
    onPrimary = Color(0xFF180000),
    primaryContainer = Color(0xFF3A0705),
    onPrimaryContainer = Color(0xFFE8574C),
    secondary = Color(0xFFB3261C),
    onSecondary = Color(0xFF180000),
    secondaryContainer = Color(0xFF330504),
    onSecondaryContainer = Color(0xFFDD4A40),
    tertiary = Color(0xFFC93A2F),
    onTertiary = Color(0xFF180000),
    tertiaryContainer = Color(0xFF330504),
    onTertiaryContainer = Color(0xFFDD4A40),
    error = Color(0xFFFF6A5C),
    onError = Color(0xFF180000),
    errorContainer = Color(0xFF4A0906),
    onErrorContainer = Color(0xFFFF6A5C),
    background = Color(0xFF050000),
    onBackground = Color(0xFFD93A2F),
    surface = Color(0xFF050000),
    onSurface = Color(0xFFD93A2F),
    surfaceVariant = Color(0xFF250403),
    onSurfaceVariant = Color(0xFFA3241B),
    surfaceContainerLowest = Color(0xFF020000),
    surfaceContainerLow = Color(0xFF0C0101),
    surfaceContainer = Color(0xFF120202),
    surfaceContainerHigh = Color(0xFF1B0303),
    surfaceContainerHighest = Color(0xFF260404),
    outline = Color(0xFF5A100B),
    outlineVariant = Color(0xFF380806)
)

/** For numbers that change in place: fixed-width digits stop them from jittering. */
val ReadoutStyle = TextStyle(fontFamily = FontFamily.Monospace, fontWeight = FontWeight.Medium, fontSize = 13.sp)

private val AppTypography = Typography().run {
    copy(
        headlineSmall = headlineSmall.copy(fontWeight = FontWeight.SemiBold, fontSize = 22.sp, letterSpacing = (-0.2).sp),
        titleLarge = titleLarge.copy(fontWeight = FontWeight.SemiBold, fontSize = 20.sp),
        titleMedium = titleMedium.copy(fontWeight = FontWeight.SemiBold, fontSize = 16.sp),
        bodyMedium = bodyMedium.copy(lineHeight = 20.sp)
    )
}

private val AppShapes = Shapes(
    small = RoundedCornerShape(8.dp),
    medium = RoundedCornerShape(14.dp),
    large = RoundedCornerShape(20.dp)
)

// Everything becomes red luminance, photos and camera view included.
private val redFilter by lazy {
    RenderEffect.createColorFilterEffect(
        ColorMatrixColorFilter(
            floatArrayOf(
                0.30f, 0.45f, 0.11f, 0f, 0f,
                0f, 0f, 0f, 0f, 0f,
                0f, 0f, 0f, 0f, 0f,
                0f, 0f, 0f, 1f, 0f
            )
        )
    ).asComposeRenderEffect()
}

@Composable
fun DarkSkyTheme(redNightMode: Boolean = false, content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = if (redNightMode) RedColors else NightColors,
        typography = AppTypography,
        shapes = AppShapes
    ) {
        CompositionLocalProvider(LocalContentColor provides MaterialTheme.colorScheme.onBackground) {
            Box(
                Modifier
                    .fillMaxSize()
                    .graphicsLayer { renderEffect = if (redNightMode) redFilter else null }
                    .background(MaterialTheme.colorScheme.background)
            ) { content() }
        }
    }
}
