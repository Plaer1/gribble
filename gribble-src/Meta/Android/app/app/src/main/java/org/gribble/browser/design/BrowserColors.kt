package org.gribble.browser.design

import org.gribble.browser.uiText

import android.content.Context
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.compositeOver
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.graphics.toArgb
import androidx.core.graphics.ColorUtils
import org.gribble.browser.engine.SceneAssets
import org.json.JSONObject

internal data class BrowserColor(val key: String, val label: String, val swatch: Color, val preset: JSONObject)

internal fun contrast(a: Color,b: Color): Float {
    val x = a.luminance()
    val y = b.luminance()
    return (maxOf(x,y)+.05f)/(minOf(x,y)+.05f)
}

private fun Color.hsl() = FloatArray(3).also { ColorUtils.colorToHSL(toArgb(),it) }

// Android uses the same accent for button fills and small text.
private fun readable(base: Color, dark: Boolean, surfaces: List<Color>): Color {
    val hsl = base.hsl()
    var current = base
    repeat(51) {
        if (surfaces.all { contrast(current,it) >= 4.5f }) return current
        hsl[2] = (hsl[2] + if (dark) .02f else -.02f).coerceIn(0f,1f)
        current = Color(ColorUtils.HSLToColor(hsl))
    }
    return current
}

internal class BrowserColors(context: Context, private val dark: Boolean) {
    private val data = JSONObject(SceneAssets.read(context,"chrome.json"))
    val themes = data.getJSONArray("themes").let { rows ->
        List(rows.length()) { index ->
            val row = rows.getJSONObject(index)
            BrowserColor(row.getString("key"),uiText(row.getString("label")),
                Color(android.graphics.Color.parseColor(row.getString("color"))),
                row)
        }
    }

    fun palette(key: String): Design.ChromePalette {
        val theme = themes.firstOrNull { it.key == key } ?: themes.first { it.key == "open-clank" }
        val clank = theme.key == "open-clank"
        val mode = if (dark) "dark" else "light"
        val colors = data.getJSONObject("bases").getJSONObject(if (clank) "open_clank_$mode" else mode)
        val preset = theme.preset
        val usePreset = !clank && preset.getBoolean("dark") == dark
        fun role(name: String): Color {
            val key = if (!usePreset) null else when (name) {
                "toolbar", "surface" -> "panel"
                "page", "strip", "sidebar", "field", "field_focused" -> "page"
                "icon", "text", "muted" -> "ink"
                "separator", "divider" -> "border"
                else -> null
            }
            return Color(android.graphics.Color.parseColor(if (key == null) colors.getString(name) else preset.getString(key)))
        }
        val toolbar = role("toolbar")
        val sheet = role("surface")
        val page = role("page")
        val strip = role("strip")
        val sidebar = role("sidebar")
        val field = role("field").compositeOver(toolbar)
        return Design.ChromePalette(strip,toolbar,sidebar,field,role("field_focused"),
            role("text"),readable(role("muted"),dark,listOf(toolbar,sheet,page,strip,field)),
            role("icon"),role("disabled"),role("separator"),role("divider"),page,
            role("hover"),readable(theme.swatch,dark,listOf(toolbar,sheet,page,strip,sidebar,field)),sheet,page,dark)
    }
}

internal fun Design.ChromePalette.materialColors() = (if (isDark) darkColorScheme() else lightColorScheme()).copy(
    primary = accent, onPrimary = if (isDark) Color.Black else Color.White,
    primaryContainer = accent.copy(alpha=.16f).compositeOver(toolbar), onPrimaryContainer = text,
    secondary = accent, onSecondary = if (isDark) Color.Black else Color.White,
    secondaryContainer = field, onSecondaryContainer = text,
    background = page, onBackground = text, surface = toolbar, onSurface = text,
    surfaceVariant = field, onSurfaceVariant = muted, surfaceTint = accent,
    surfaceContainerLowest = page, surfaceContainerLow = sheet, surfaceContainer = sheet,
    surfaceContainerHigh = sheet, surfaceContainerHighest = field,
    outline = muted, outlineVariant = separator,
)
