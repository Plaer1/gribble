package org.gribble.browser.ui

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.mandatorySystemGestures
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBars
import androidx.compose.foundation.layout.union
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.remember
import org.gribble.browser.ui.shared.LocalTabDrag
import org.gribble.browser.ui.shared.StackDrag
import org.gribble.browser.ui.shared.TileViewport
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.phone.PhoneBrowserChrome
import org.gribble.browser.ui.tablet.TabletBrowserChrome

/**
 * Chooses phone vs tablet chrome from window width.
 *
 * Quiet, no missing info: compact / narrow uses the phone shell (bottom bar,
 * tabs sheet); wide (≥ Design.Size.tabRailMinWidthPx, design §3) uses the
 * tablet shell (leading tab rail). Portrait tablets below the rail minimum
 * fall back to phone chrome so layout is correct at every size.
 */
@Composable
fun AdaptiveBrowserRoot(model: BrowserModel) {
    LaunchedEffect(Unit) { model.start() }

    androidx.activity.compose.BackHandler(enabled = model.isFinding || model.canGoBack ||
        model.splitTabId != 0 || model.tabs.size > 1) {
        when {
            model.isFinding -> model.endFind()
            model.splitTabId != 0 -> model.closeSplit()
            model.canGoBack -> model.goBack()
            else -> model.closeActiveTab()
        }
    }
    BoxWithConstraints(modifier = Modifier.fillMaxSize()) {
        val useRail = maxWidth >= Design.Size.tabRailMinWidthPx.dp
        // Edge-to-edge is enabled in MainActivity. Interactive chrome must sit
        // *below* the status bar / *above* the nav bar; the painted background
        // still fills the inset regions.
        val safe = Modifier.chromeSafeDrawing()
        if (model.openPage != org.gribble.browser.model.ChromePage.None) {
            org.gribble.browser.ui.pages.ChromePageHost(model = model)
            return@BoxWithConstraints
        }
        CompositionLocalProvider(LocalTabDrag provides remember(model) { StackDrag(model) }) {
            if (useRail) TabletBrowserChrome(model = model, contentPadding = safe)
            else PhoneBrowserChrome(model = model, contentPadding = safe)
        }
    }
}

/**
 * Status + nav + cutout + mandatory system-gesture insets for interactive
 * chrome (MobileDesign §4 safe areas). Backgrounds still draw behind these;
 * use this on controls and rows that must be tappable.
 *
 * Quiet, no missing info: full `systemGestures` (side back-gesture strips)
 * is **not** included — that would inset left/right chrome by ~78px on this
 * profile and shrink the toolbar. Side-gesture strips stay edge-swipe only.
 */
@Composable
fun Modifier.chromeSafeDrawing(): Modifier = this.windowInsetsPadding(
    WindowInsets.statusBars
        .union(WindowInsets.navigationBars)
        .union(WindowInsets.displayCutout)
        .union(WindowInsets.mandatorySystemGestures),
)

/** Thin load progress under the address field (design §6). */
@Composable
fun LoadProgressBar(model: BrowserModel) {
    val chrome = Design.chrome()
    val label = stringResource(R.string.cd_loading_progress)
    val pct = (model.loadProgress * 100).toInt()
    Box(
        modifier = Modifier
            .fillMaxWidth()
            .height(Design.Size.progress)
            .semantics {
                contentDescription = uiText("%1: %2 percent", label, pct)
            },
    ) {
        if (model.isLoading || model.loadProgress < 1.0) {
            Box(
                modifier = Modifier
                    .fillMaxWidth(fraction = model.loadProgress.toFloat().coerceIn(0f, 1f))
                    .height(Design.Size.progress)
                    .background(chrome.accent),
            )
        }
    }
}

/**
 * Hosts the active renderer and optional second pane.
 */
@Composable
fun PageViewport(model: BrowserModel) {
    val tab = model.activeTab
    if (tab == null || (model.tiles==null && tab.url.isEmpty() && (!tab.native || model.engine.nativeTabs[tab.id]?.dashboard == true))) {
        org.gribble.browser.ui.pages.NewTabPage(model)
        return
    }
    TileViewport(model,tab.id)
}

/**
 * Letter-tile favicon fallback (design §5 tile palette).
 * Tiles use the light Open Clank brand accents, so the letter is dark ink
 * (`Chrome.lightText`) for contrast — same as desktop / iOS.
 */
@Composable
fun FaviconTile(url: String, title: String) {
    val source = if (title.isNotEmpty()) title else url
    val letter = source.trim().firstOrNull()?.uppercaseChar()?.toString() ?: "?"
    val color = Design.Colors.tileFor(if (url.isNotEmpty()) url else title)
    Box(
        modifier = Modifier
            .size(Design.Size.favicon)
            .clip(RoundedCornerShape(6.dp))
            .background(color),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = letter,
            color = androidx.compose.ui.graphics.Color(0xFF17202A),
            style = Design.Font.comic(12, FontWeight.Bold),
        )
    }
}
