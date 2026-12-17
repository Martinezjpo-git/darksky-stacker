package com.darksky.stacker.ui.theme

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color

private val AstroDarkColors = darkColorScheme(
    primary = Color(0xFF60A5FA),
    onPrimary = Color(0xFF061326),
    primaryContainer = Color(0xFF172554),
    onPrimaryContainer = Color(0xFFDBEAFE),
    secondary = Color(0xFFA78BFA),
    onSecondary = Color(0xFF1A0B3B),
    secondaryContainer = Color(0xFF2E1065),
    onSecondaryContainer = Color(0xFFEDE9FE),
    tertiary = Color(0xFF34D399),
    background = Color(0xFF060913),
    onBackground = Color(0xFFE2E8F0),
    surface = Color(0xFF0D1324),
    onSurface = Color(0xFFE2E8F0),
    surfaceVariant = Color(0xFF161F36),
    onSurfaceVariant = Color(0xFF94A3B8),
    outline = Color(0xFF2B3757),
    error = Color(0xFFF87171)
)

// Optional Red Night-Vision Theme (preserves dark-adapted eyesight under dark skies!)
private val RedNightVisionColors = darkColorScheme(
    primary = Color(0xFFDC2626),
    onPrimary = Color(0xFF1F0303),
    primaryContainer = Color(0xFF3B0808),
    onPrimaryContainer = Color(0xFFFCA5A5),
    secondary = Color(0xFFB91C1C),
    onSecondary = Color(0xFF1F0303),
    background = Color(0xFF050000),
    onBackground = Color(0xFFEF4444),
    surface = Color(0xFF120202),
    onSurface = Color(0xFFEF4444),
    surfaceVariant = Color(0xFF220505),
    onSurfaceVariant = Color(0xFFB91C1C),
    outline = Color(0xFF450A0A),
    error = Color(0xFFF87171)
)

@Composable
fun DarkSkyTheme(
    redNightMode: Boolean = false,
    content: @Composable () -> Unit
) {
    MaterialTheme(
        colorScheme = if (redNightMode) RedNightVisionColors else AstroDarkColors,
        content = content
    )
}
