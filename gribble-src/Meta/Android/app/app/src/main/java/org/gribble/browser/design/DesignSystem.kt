package org.gribble.browser.design

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.platform.LocalContext
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.ReadOnlyComposable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.gribble.browser.R

import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.runtime.remember
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.Dp
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.desktopFonts
import org.gribble.browser.data.resolvedInterfaceFont

/** Interface preferences apply to Compose, independently of website zoom. */
object Design {
    private val LocalCompact = staticCompositionLocalOf { false }
    private val LocalRadius = staticCompositionLocalOf<Float?> { null }
    private val LocalFace = staticCompositionLocalOf<FontFamily?> { null }
    @Composable @ReadOnlyComposable fun corner(base: Dp) = LocalRadius.current?.let { base * it } ?: base
    @Composable @ReadOnlyComposable fun spacing(base: Dp) = if (LocalCompact.current) base * .65f else base

    object Space {
        val xs = 4.dp
        val sm @Composable @ReadOnlyComposable get() = spacing(8.dp)
        val md @Composable @ReadOnlyComposable get() = spacing(12.dp)
        val lg @Composable @ReadOnlyComposable get() = spacing(16.dp)
        val xl @Composable @ReadOnlyComposable get() = spacing(24.dp)
    }

    object Size {
        val toolbarHeight @Composable @ReadOnlyComposable get() = if (LocalCompact.current) 48.dp else 56.dp
        val addressBarHeight = 44.dp
        val hitMin = 44.dp
        val cornerMd @Composable @ReadOnlyComposable get() = corner(12.dp)
        val cornerPill @Composable @ReadOnlyComposable get() = corner(22.dp)
        val cornerSheet @Composable @ReadOnlyComposable get() = corner(20.dp)
        val tabRailMin = 240.dp
        val tabRailMax = 320.dp
        val progress = 2.dp
        val icon = 22.dp
        val iconLg = 26.dp
        val favicon = 22.dp
        val brandBandHeight = 4.dp
        const val tabRailMinWidthPx = 834
        val bottomBarHeight = 56.dp
        val menuTile = 84.dp
    }

    /** Comic Clank UI type (desktop identity; optional on modern chrome). */
    object Font {
        val comicFamily = FontFamily(
            Font(R.font.comic_clank_regular, FontWeight.Normal),
            Font(R.font.comic_clank_regular, FontWeight.Medium),
            Font(R.font.comic_clank_semi_bold, FontWeight.SemiBold),
            Font(R.font.comic_clank_bold, FontWeight.Bold),
        )

        @Composable @ReadOnlyComposable fun comic(sizeSp: Int, weight: FontWeight = FontWeight.Normal): TextStyle =
            TextStyle(
                fontFamily = LocalFace.current ?: comicFamily,
                fontWeight = weight,
                fontSize = sizeSp.sp,
                lineHeight = (sizeSp * 1.3).sp,
            )

        /** System-style chrome type (modern screenshots). */
        @Composable @ReadOnlyComposable fun ui(sizeSp: Int, weight: FontWeight = FontWeight.Normal): TextStyle =
            TextStyle(
                fontFamily = LocalFace.current ?: FontFamily.Default,
                fontWeight = weight,
                fontSize = sizeSp.sp,
                lineHeight = (sizeSp * 1.25).sp,
            )

        val title @Composable @ReadOnlyComposable get() = comic(20, FontWeight.SemiBold)
        val subtitle @Composable @ReadOnlyComposable get() = ui(17, FontWeight.SemiBold)
        val body @Composable @ReadOnlyComposable get() = ui(16)
        val bodySmall @Composable @ReadOnlyComposable get() = ui(14)
        val caption @Composable @ReadOnlyComposable get() = ui(12)
        val label @Composable @ReadOnlyComposable get() = ui(13, FontWeight.Medium)
        val address @Composable @ReadOnlyComposable get() = ui(15)
        val tile @Composable @ReadOnlyComposable get() = ui(12)
        val settingsTitle @Composable @ReadOnlyComposable get() = ui(22, FontWeight.Bold)
        val settingsItem @Composable @ReadOnlyComposable get() = ui(17)
        val settingsSub @Composable @ReadOnlyComposable get() = ui(14)
    }

    /** Open Clank brand accents (stack colors + optional brand band). */
    @Immutable
    object Brand {
        val gold = Color(0xFFF6BE48)
        val cyan = Color(0xFF62C7E8)
        val green = Color(0xFFA8DE53)
        val coral = Color(0xFFFF776E)
        val pink = Color(0xFFED6AB0)
        val accents = listOf(gold, cyan, green, coral, pink)

        fun stackColor(id: Int): Color {
            val index = (maxOf(id, 1) - 1) % accents.size
            return accents[index]
        }

        fun stackColorForIdOrIndex(stackId: Int, colorIndex: Int): Color =
            if (colorIndex in 1..5) accents[colorIndex - 1] else stackColor(stackId)
    }

    private val LocalChrome = staticCompositionLocalOf<ChromePalette> { error("GribbleTheme required") }
    internal val LocalColors = staticCompositionLocalOf<BrowserColors> { error("GribbleTheme required") }

    @Immutable
    data class ChromePalette(
        val strip: Color,
        val toolbar: Color,
        val sidebar: Color,
        val field: Color,
        val fieldFocused: Color,
        val text: Color,
        val muted: Color,
        val icon: Color,
        val disabled: Color,
        val separator: Color,
        val divider: Color,
        val page: Color,
        val hover: Color,
        val accent: Color,
        val sheet: Color,
        val root: Color,
        val isDark: Boolean,
    )

    @Composable
    fun GribbleTheme(
        prefs: UserSettings,
        darkTheme: Boolean = isSystemInDarkTheme(),
        content: @Composable () -> Unit,
    ) {
        val context = LocalContext.current
        val colors = remember(context,darkTheme) { BrowserColors(context,darkTheme) }
        val palette = remember(colors,prefs.colorTheme) { colors.palette(prefs.colorTheme) }
        val key = resolvedInterfaceFont(prefs.interfaceFont,prefs.colorTheme)
        val family = remember(key) { when (key) {
            "comic" -> Font.comicFamily
            "system" -> FontFamily.Default
            "serif" -> FontFamily.Serif
            "mono" -> FontFamily.Monospace
            "cursive" -> FontFamily.Cursive
            else -> desktopFonts[key]?.let {
                FontFamily(android.graphics.Typeface.create(it,android.graphics.Typeface.NORMAL))
            } ?: FontFamily.Default
        } }
        val density = LocalDensity.current
        val scale = (prefs.interfaceSize.toFloatOrNull() ?: 16f) / 16f
        val radius = if (prefs.customEdges) prefs.roundness.toFloat()/50f else null
        val typography = remember(family) {
            val base = Typography()
            base.copy(
                displayLarge = base.displayLarge.copy(fontFamily = family),
                displayMedium = base.displayMedium.copy(fontFamily = family),
                displaySmall = base.displaySmall.copy(fontFamily = family),
                headlineLarge = base.headlineLarge.copy(fontFamily = family),
                headlineMedium = base.headlineMedium.copy(fontFamily = family),
                headlineSmall = base.headlineSmall.copy(fontFamily = family),
                bodyLarge = base.bodyLarge.copy(fontFamily = family),
                bodyMedium = base.bodyMedium.copy(fontFamily = family),
                bodySmall = base.bodySmall.copy(fontFamily = family),
                labelLarge = base.labelLarge.copy(fontFamily = family),
                labelMedium = base.labelMedium.copy(fontFamily = family),
                labelSmall = base.labelSmall.copy(fontFamily = family),
                titleLarge = base.titleLarge.copy(fontFamily = family),
                titleMedium = base.titleMedium.copy(fontFamily = family),
                titleSmall = base.titleSmall.copy(fontFamily = family),
            )
        }
        CompositionLocalProvider(
            LocalColors provides colors, LocalChrome provides palette,
            LocalDensity provides Density(density.density,density.fontScale * scale),
            LocalCompact provides prefs.compact, LocalFace provides family, LocalRadius provides radius
        ) {
            MaterialTheme(
                colorScheme = remember(palette) { palette.materialColors() },
                typography = typography,
                shapes = Shapes(extraSmall=RoundedCornerShape(corner(4.dp)),
                    small=RoundedCornerShape(corner(8.dp)), medium=RoundedCornerShape(corner(12.dp)),
                    large=RoundedCornerShape(corner(16.dp)), extraLarge=RoundedCornerShape(corner(28.dp))),
                content = content,
            )
        }
    }

    @Composable
    @ReadOnlyComposable
    fun chrome(): ChromePalette =
        LocalChrome.current

    @Composable
    @ReadOnlyComposable
    fun accent(): Color = chrome().accent

    /** Compatibility aliases for older call sites; prefer [Brand] / [chrome]. */
    object Colors {
        val accentLight = Brand.gold
        val accentDark = Brand.gold
        val tilePalette = Brand.accents

        fun tileFor(key: String): Color = Brand.stackColor(stableHash(key))

        private fun stableHash(key: String): Int {
            if (key.isEmpty()) return 1
            var h = 0
            for (ch in key) h = 31 * h + ch.code
            return (Math.floorMod(h, Brand.accents.size)) + 1
        }
    }
}
