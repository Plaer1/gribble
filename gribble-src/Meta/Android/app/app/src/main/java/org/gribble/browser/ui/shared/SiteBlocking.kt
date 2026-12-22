package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import org.gribble.browser.engine.ElementMode
import org.gribble.browser.engine.elementHost
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Shield
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.blockingSite
import org.gribble.browser.data.exemptSites
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.pages.Note
import org.gribble.browser.ui.pages.Toggle

@Composable
internal fun SiteBlocking(model: BrowserModel, identity: @Composable () -> Unit) {
    val page = model.activeTab
    val host = remember(page?.url) { page?.let { blockingSite(it.url) } }
    if (page == null || host == null || model.isEditingAddress) {
        identity()
        return
    }
    val chrome = Design.chrome()
    val exempt = remember(host,model.settings.blockerExceptions) { host in model.settings.exemptSites() }
    val enabled = model.contentBlocking && !exempt
    var open by remember(page.id,page.url) { mutableStateOf(false) }
    IconButton(onClick = { open = true },modifier = Modifier.size(40.dp).semantics {
        contentDescription = uiText("Site blocking controls")
    }) {
        Box(Modifier.size(30.dp),contentAlignment=Alignment.Center) {
            identity()
            Icon(Icons.Filled.Shield, if (enabled) uiText("Blocking on") else uiText("Blocking off"),
                Modifier.align(Alignment.BottomEnd).size(14.dp).background(chrome.field,CircleShape),
                tint = if (enabled) chrome.accent else chrome.muted)
        }
    }
    if (!open) return
    val counter = model.engine.pageBlocks(page.id)
    AlertDialog(onDismissRequest = { open = false }, containerColor = chrome.toolbar,
        title = { Text(host,style=Design.Font.title,color=chrome.text) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()),verticalArrangement = Arrangement.spacedBy(12.dp)) {
                if (!model.contentBlocking) Note(uiText("Content blocking is off for all sites."))
                else if (page.isPrivate) {
                    Note(if (enabled) uiText("Blocking is on for this site.") else uiText("This host is exempt."))
                    Note(uiText("Open a regular tab to save a site exception."))
                } else {
                    Toggle(uiText("Block content on this site"),enabled) {
                        model.setSiteBlocking(page.id,host,it)
                    }
                    Note(uiText("Saved for this exact host in both engines. Reload to apply network changes."))
                }
                if (counter != null) {
                    val count by counter.collectAsState()
                    Text(uiText("%1 blocked on this page", count),style=Design.Font.body,color=chrome.text)
                }
                val native = model.engine.nativeTabs[page.id]
                if (native?.applyingFilters == true) Note(uiText("Applying filters…"))
                else if (enabled && elementHost(page.url,page.isPrivate) == host) {
                    when {
                        page.isLoading -> Note(uiText("Wait for the page to finish loading."))
                        page.native && native?.ready != true -> Note(uiText("Start this tab to pick elements."))
                        !page.native && !model.settings.javaScriptEnabled -> Note(uiText("Enable JavaScript to pick elements in WebView."))
                        else -> {
                            HorizontalDivider()
                            for (mode in listOf(ElementMode.Block,ElementMode.Zap)) {
                                if (mode == ElementMode.Block && (!model.settings.cosmeticFilters || !model.settings.useMyFilters))
                                    Note(uiText("Enable cosmetic filters and My filters to save element rules."))
                                else TextButton(onClick = {
                                    open = false
                                    model.picking = mode
                                }) { Text(mode.label) }
                            }
                        }
                    }
                }
            }
        },
        dismissButton = { TextButton(onClick = {
            open = false
            model.showBlockingSettings()
        }) { Text(uiText("Filter settings")) } },
        confirmButton = { TextButton(onClick = { open = false }) { Text(uiText("Done")) } })
}
