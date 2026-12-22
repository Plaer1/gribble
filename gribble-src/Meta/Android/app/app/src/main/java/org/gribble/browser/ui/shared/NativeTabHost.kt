package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import android.view.ViewGroup
import android.widget.FrameLayout
import androidx.activity.ComponentActivity
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import org.gribble.browser.design.Design
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel

@Composable
internal fun NativeTabHost(model: BrowserModel, tab: NativeTab, page: GribbleEngineBox.Tab, modifier: Modifier) {
    val address = page.url
    val active = model.activeTabId == tab.id
    val mode = if (active) model.picking else null
    val host = org.gribble.browser.data.appearanceHost(address)
    val activity = LocalContext.current as ComponentActivity
    val chrome = Design.chrome()
    LaunchedEffect(tab,activity) { tab.attach(activity) }
    Column(modifier.fillMaxSize().background(chrome.page)) {
        val view = tab.surface
        if (!page.isPrivate && mode != null && host != null && view != null && tab.ready && !page.isLoading) {
            NativeElementPicker(model,tab,view,address,host,mode)
        } else BoxWithConstraints(Modifier.fillMaxWidth().background(chrome.toolbar)) {
            val compact=maxWidth<340.dp
            Row(Modifier.fillMaxWidth().padding(horizontal=if (compact) 6.dp else 12.dp),
                verticalAlignment = Alignment.CenterVertically) {
                val ticket = tab.windowTicket
                if (ticket != 0) {
                    TextButton(onClick = { view?.closeWindow(ticket) },modifier=Modifier.weight(1f)) {
                        Text(uiText("Close window"),color=chrome.accent)
                    }
                } else Text(if (tab.applyingFilters) uiText("Applying filters…") else if (page.isPrivate) uiText("Gribble · No history") else if (compact) uiText("Gribble") else uiText("Gribble · Experimental"), maxLines=1,overflow=TextOverflow.Ellipsis,color = chrome.accent, style = MaterialTheme.typography.labelMedium,
                    modifier = Modifier.weight(1f).padding(vertical = 6.dp))
                if (host != null && active && mode == null) {
                    if (compact) Box {
                        var expanded by remember { mutableStateOf(false) }
                        IconButton(onClick={expanded=true}) {
                            Icon(Icons.Default.MoreVert,uiText("Page appearance"),tint=chrome.icon)
                        }
                        DropdownMenu(expanded,{expanded=false}) {
                            DropdownMenuItem(text={Text(uiText("Dark Reader"))},onClick={expanded=false;model.showDarkSettings()})
                            DropdownMenuItem(text={Text(uiText("Patterns"))},onClick={expanded=false;model.showBackgroundSettings()})
                        }
                    } else {
                        TextButton(onClick = { model.showDarkSettings() }) { Text(uiText("Dark Reader"), color = chrome.text) }
                        TextButton(onClick = { model.showBackgroundSettings() }) { Text(uiText("Patterns"), color = chrome.text) }
                    }
                }
            }
        }
        if (tab.fixWarning) {
            Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp),verticalAlignment = Alignment.CenterVertically) {
                Text(uiText("Dark Reader site fixes are out of date in this tab."),Modifier.weight(1f),
                    color = chrome.text,style = MaterialTheme.typography.bodySmall)
                TextButton(enabled = !tab.updatingFixes,onClick = tab::retrySiteFixes) { Text(uiText("Retry")) }
            }
        }
        Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) {
            if (view != null) key(view) {
                NewPageFocus(model, tab.id) { view.requestFocus() }
                AndroidView(factory = { context ->
                    FrameLayout(context).apply {
                        (view.parent as? ViewGroup)?.removeView(view)
                        addView(view,-1,-1)
                    }
                }, modifier = Modifier.fillMaxSize(), onRelease = { it.removeAllViews() }, update = {})
            }
            if (address.isNotEmpty() && tab.ready && tab.problem.isEmpty()) LoadingWallpaper(model,tab.id)
            if (address.isEmpty() || tab.problem.isNotEmpty() || !tab.ready) {
                Column(Modifier.fillMaxSize().background(chrome.page).padding(28.dp),
                    verticalArrangement = Arrangement.spacedBy(14.dp,Alignment.CenterVertically)) {
                    if (tab.problem.isNotEmpty()) {
                        Text(tab.problem, color = chrome.text)
                        Button(onClick = { tab.restart(activity) }) { Text(uiText("Restart tab")) }
                    } else if (address.isEmpty()) {
                        Text(uiText("Browse with Gribble"), style = MaterialTheme.typography.headlineSmall, color = chrome.text)
                        Text(uiText("Enter an HTTPS address in the address bar. This tab uses Gribble’s own renderer and your content blocking settings."), color = chrome.text)
                        Text(if (page.isPrivate) uiText("This tab skips history and session restore. Its cookies are separate and temporary.")
                            else uiText("Regular history applies. Cookies and site storage are temporary. You can opt into reopening addresses in Tabs and startup."), color = chrome.text)
                        Text(uiText("Audio follows your tab settings while Gribble is on screen. Avoid sensitive sites while testing."), color = chrome.accent)
                    } else Text(uiText("Starting Gribble…"), color = chrome.text)
                }
            }
        }
    }
}
