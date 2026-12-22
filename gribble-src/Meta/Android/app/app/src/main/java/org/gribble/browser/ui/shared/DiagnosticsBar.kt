package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Feedback
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONArray

@Composable
internal fun FeedbackButton(model: BrowserModel) {
    if (model.settings.showFeedback && !model.isEditingAddress)
        IconButton(onClick=model::showFeedbackSettings) {
            Icon(Icons.Filled.Feedback,uiText("Feedback"),Modifier.size(20.dp),tint=Design.chrome().icon)
        }
}

internal const val PAGE_TIMING = """
(() => {
    const navigation = performance.getEntriesByType('navigation')[0];
    return [Math.round(navigation?.loadEventEnd || 0), performance.getEntriesByType('resource').length];
})()
"""

internal fun timingLabel(raw: String?): String? = runCatching {
    require(raw != null && raw.length <= 64)
    val numbers = JSONArray(raw)
    require(numbers.length() == 2)
    val elapsed = numbers.getLong(0)
    val count = numbers.getLong(1)
    require(elapsed in 1..86400000L && count in 0..1000000L)
    uiText("Load %1 ms  ·  %2 recorded resources", elapsed, count)
}.getOrNull()

@Composable
internal fun DiagnosticsBar(model: BrowserModel) {
    if (!model.settings.tabMonitor || model.openPage != ChromePage.None) return
    val tab = model.activeTab ?: return
    if (!tab.url.startsWith("https://")) return
    if (tab.native) {
        if (tab.isPrivate) return
        val native = model.engine.nativeTab ?: return
        if (native.ready) native.surface?.let { GribbleMonitor(it) }
        return
    }
    val view = model.engine.webViewForTab(tab.id) ?: return
    key(view,tab.url,model.isLoading,model.settings.javaScriptEnabled) {
        var reading by remember { mutableStateOf(uiText("Measuring…")) }
        var refresh by remember { mutableIntStateOf(0) }
        val enabled = model.settings.javaScriptEnabled && !model.isLoading
        if (enabled) DisposableEffect(refresh) {
            var current = true
            view.evaluateJavascript(PAGE_TIMING) { raw ->
                if (current) reading = timingLabel(raw) ?: uiText("Timing unavailable")
            }
            onDispose { current = false }
        }
        val text = when {
            model.isLoading -> uiText("Loading…")
            !enabled -> uiText("Page timing requires JavaScript")
            else -> reading
        }
        Text(text,style=Design.Font.bodySmall,color=Design.chrome().muted,
            modifier=Modifier.fillMaxWidth().clickable(enabled=enabled,onClickLabel=uiText("Refresh page timing")) { refresh++ }
                .padding(horizontal=14.dp,vertical=6.dp))
    }
}
