package dev.fiveos.app.ui

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color

val BgObsidian     = Color(0xFF090D16)
val SurfaceCard    = Color(0xFF111827)
val SurfaceSubtle  = Color(0xFF1E293B)
val AccentCyan     = Color(0xFF38BDF8)
val AccentEmerald  = Color(0xFF10B981)
val AccentAmber    = Color(0xFFF59E0B)
val AccentViolet   = Color(0xFF818CF8)
val AccentRose     = Color(0xFFF43F5E)
val TextPrimary    = Color(0xFFF8FAFC)
val TextSecondary  = Color(0xFF94A3B8)

private val FiveOsDarkColors = darkColorScheme(
    primary = AccentCyan,
    secondary = AccentViolet,
    tertiary = AccentEmerald,
    background = BgObsidian,
    surface = SurfaceCard,
    surfaceVariant = SurfaceSubtle,
    onPrimary = Color(0xFF03101B),
    onBackground = TextPrimary,
    onSurface = TextPrimary,
    onSurfaceVariant = TextSecondary,
)

@Composable
fun FiveOsTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = FiveOsDarkColors,
        content = content,
    )
}
