package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.*
import androidx.compose.ui.window.*
import androidx.lifecycle.compose.LifecycleResumeEffect
import kotlinx.coroutines.delay
import org.gribble.browser.design.Design
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.model.BrowserModel
import org.gribble.renderercheck.LiveSurface

private class PreviewPosition(val side: Boolean) : PopupPositionProvider {
    override fun calculatePosition(anchorBounds: IntRect, windowSize: IntSize,
                                   layoutDirection: LayoutDirection, popupContentSize: IntSize): IntOffset {
        if (side && windowSize.width-anchorBounds.width>=popupContentSize.width) {
            val x = if (anchorBounds.left >= popupContentSize.width) anchorBounds.left-popupContentSize.width else anchorBounds.right
            return IntOffset(x,anchorBounds.top.coerceIn(0,(windowSize.height-popupContentSize.height).coerceAtLeast(0)))
        }
        val x = anchorBounds.center.x-popupContentSize.width/2
        val y = if (windowSize.height-anchorBounds.bottom >= popupContentSize.height)
            anchorBounds.bottom else anchorBounds.top-popupContentSize.height
        return IntOffset(x.coerceIn(0,(windowSize.width-popupContentSize.width).coerceAtLeast(0)),y.coerceAtLeast(0))
    }
}

@Composable
internal fun HoverPreview(model: BrowserModel, tab: Tab, hovered: Boolean, side: Boolean=false) {
    val controls = model.tabControls
    if (!hovered || !model.settings.hoverPreview || controls.previewing!=null ||
        controls.selection.isNotEmpty() || controls.editingAddress!=null || controls.cycle.isNotEmpty()) return
    var visible by remember(tab.id,model.activeTabId) { mutableStateOf(false) }
    LaunchedEffect(tab.id,model.activeTabId) {
        delay(350)
        visible=true
    }
    if (visible) Popup(popupPositionProvider=remember(side) { PreviewPosition(side) },
        properties=PopupProperties(focusable=false,dismissOnClickOutside=false)) {
        PreviewCard(model,tab)
    }
}

@Composable
internal fun TouchPreview(model: BrowserModel) {
    val id = model.tabControls.previewing ?: return
    val tab = model.tabs.firstOrNull { it.id==id } ?: return
    fun close() { model.tabControls.previewing=null }
    Dialog(onDismissRequest=::close) { PreviewCard(model,tab,::close) }
}

@Composable
private fun PreviewCard(model: BrowserModel, tab: Tab, close: (() -> Unit)? = null) {
    val chrome = Design.chrome()
    Surface(Modifier.width(268.dp).semantics { contentDescription=uiText("Tab preview") },
        color=chrome.page,contentColor=chrome.text,shape=MaterialTheme.shapes.medium,shadowElevation=6.dp) {
        Column(Modifier.padding(12.dp),verticalArrangement=Arrangement.spacedBy(5.dp)) {
            if (tab.isPrivate) {
                Text(uiText("No history"),style=MaterialTheme.typography.titleSmall)
                Text(uiText("Preview hidden for private tabs"),style=Design.Font.caption,color=chrome.muted)
            } else {
                val controls = model.tabControls
                val live = if (tab.native && !tab.sleeping) model.engine.nativeTabs[tab.id]?.surface else null
                LaunchedEffect(tab.id,tab.url) {
                    if (!tab.native && !tab.sleeping && model.activeTabId==tab.id) controls.capture()
                }
                val image = if (live!=null && !tab.isLoading && tab.url.isNotBlank())
                    remember(live,tab.url) { live.previewFrame() } else controls.preview(tab)
                if (image!=null) Image(image.asImageBitmap(),uiText("Page thumbnail"),
                    Modifier.fillMaxWidth().heightIn(max=135.dp),contentScale=ContentScale.Fit)
                Text(controls.display(tab).ifBlank { uiText("New tab") },maxLines=2,overflow=TextOverflow.Ellipsis,
                    style=MaterialTheme.typography.titleSmall)
                if (tab.url.isNotBlank()) Text(tab.url,maxLines=2,overflow=TextOverflow.Ellipsis,
                    style=Design.Font.caption,color=chrome.muted)
                if (tab.sleeping) Text(uiText("Sleeping"),style=Design.Font.caption,color=chrome.muted)
                if (model.settings.previewMemory) PreviewMemory(live)
            }
            if (close!=null) TextButton(onClick=close,modifier=Modifier.align(androidx.compose.ui.Alignment.End)) {
                Text(uiText("Dismiss preview"))
            }
        }
    }
}

@Composable
private fun PreviewMemory(live: LiveSurface?) {
    var sample by remember(live) { mutableStateOf<GribbleSample?>(null) }
    var expired by remember(live) { mutableStateOf(false) }
    if (live!=null) LaunchedEffect(live) {
        delay(3000)
        expired=true
    }
    if (live!=null) LifecycleResumeEffect(live) {
        val callback = LiveSurface.Performance { sample=GribbleSample.parse(it) }
        live.watchPreview(callback)
        onPauseOrDispose { live.unwatchPreview(callback); sample=null }
    }
    val value = sample
    val label = when {
        live==null || (expired && value==null) -> uiText("Memory estimate unavailable")
        value==null -> uiText("Checking memory…")
        value.memory=="—" -> uiText("Memory estimate unavailable")
        value.sharing>0 -> uiText("Memory · %1 · Shared with %2 other ", value.memory, value.sharing) +
            if (value.sharing==1) "tab" else "tabs"
        else -> uiText("Memory · %1", value.memory)
    }
    Text(label,style=Design.Font.caption,color=Design.chrome().muted)
}
