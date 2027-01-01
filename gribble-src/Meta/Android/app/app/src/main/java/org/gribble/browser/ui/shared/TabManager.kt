// SPDX-License-Identifier: BSD-2-Clause
package org.gribble.browser.ui.shared

import android.net.Uri
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.grid.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.englishStringResource as stringResource
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.FaviconTile
import org.gribble.browser.ui.chromeSafeDrawing
import org.gribble.browser.uiText

@Composable
fun TabManager(model: BrowserModel) {
    if (!model.showTabsSheet) return
    val chrome = Design.chrome()
    var list by rememberSaveable { mutableStateOf(model.tabControls.selection.isNotEmpty()) }
    var privateTabs by remember { mutableStateOf(model.activeTab?.isPrivate ?: model.privateSession) }
    var stacks by rememberSaveable { mutableStateOf(false) }
    // Never save search terms into the activity's saved state.
    var query by remember { mutableStateOf("") }
    fun dismiss() {
        model.tabControls.clearSelection()
        model.showTabsSheet = false
    }
    BackHandler {
        when {
            list -> { model.tabControls.clearSelection(); list = false }
            query.isNotEmpty() -> query = ""
            stacks -> stacks = false
            else -> dismiss()
        }
    }
    Surface(Modifier.fillMaxSize(), color = chrome.page, contentColor = chrome.text) {
        Column(Modifier.fillMaxSize().chromeSafeDrawing().imePadding()) {
            if (list) {
                TextButton(onClick = { model.tabControls.clearSelection(); list = false }) {
                    Icon(Icons.Default.GridView, null, tint = chrome.icon)
                    Spacer(Modifier.width(8.dp))
                    Text(uiText("Open tabs"), color = chrome.text)
                }
                TabsSheet(model)
                return@Column
            }
            val tabs = model.tabControls.strip
            val visible = tabs.filter { it.isPrivate == privateTabs }
            val groups = model.stacks.associateBy { it.id }
            val search = query.trim()
            val matching = visible.filter { tab ->
                (!stacks || tab.stackId != 0) && (search.isEmpty() ||
                    model.tabControls.display(tab).contains(search,true) || tab.url.contains(search,true) ||
                    groups[tab.stackId]?.name?.contains(search,true) == true)
            }
            Row(Modifier.fillMaxWidth().background(chrome.toolbar).padding(horizontal=4.dp),
                verticalAlignment=Alignment.CenterVertically) {
                Text(stringResource(R.string.tabs_title), Modifier.weight(1f).padding(start=10.dp),
                    style=Design.Font.title, maxLines=1, overflow=TextOverflow.Ellipsis)
                IconButton(onClick={ list=true }) { Icon(Icons.Default.ViewList,uiText("List"), tint=chrome.icon) }
                IconButton(onClick={ model.newTab(isPrivate=privateTabs, stackId=0) }) {
                    Icon(Icons.Default.Add,stringResource(if (privateTabs) R.string.menu_new_private_tab else R.string.cd_new_tab), tint=chrome.accent)
                }
                TextButton(onClick=::dismiss) { Text(stringResource(R.string.done),color=chrome.text) }
            }
            OutlinedTextField(value=query,onValueChange={ query=it },singleLine=true,
                modifier=Modifier.fillMaxWidth().padding(start=12.dp,end=12.dp,top=8.dp),
                placeholder={ Text(uiText("Search tabs"),color=chrome.muted) },
                leadingIcon={ Icon(Icons.Default.Search,null,tint=chrome.muted) },
                colors=OutlinedTextFieldDefaults.colors(focusedBorderColor=chrome.accent,unfocusedBorderColor=chrome.divider,
                    focusedTextColor=chrome.text,unfocusedTextColor=chrome.text,cursorColor=chrome.accent))
            Row(Modifier.horizontalScroll(rememberScrollState()).padding(horizontal=12.dp),
                horizontalArrangement=Arrangement.spacedBy(6.dp)) {
                val colors = FilterChipDefaults.filterChipColors(labelColor=chrome.text, selectedLabelColor=chrome.text,
                    selectedContainerColor=chrome.accent.copy(alpha=.22f))
                for (isPrivate in listOf(false,true)) {
                    FilterChip(selected=privateTabs==isPrivate, onClick={
                        if (privateTabs!=isPrivate) { query=""; privateTabs=isPrivate; stacks=false }
                    }, colors=colors,label={
                        val title = if (isPrivate) uiText("Private") else uiText("Regular")
                        Text("$title · ${tabs.count { it.isPrivate==isPrivate }}")
                    })
                }
                if (model.settings.albumCover) AssistChip(
                    onClick={ model.tabControls.begin(false, filter=matching.map { it.id }.toSet()) },
                    enabled=matching.isNotEmpty(),label={ Text(uiText("Album Cover")) },
                    leadingIcon={ Icon(Icons.Default.SwapHoriz,null,tint=chrome.accent) })
                FilterChip(selected=stacks,onClick={ stacks=!stacks },colors=colors,
                    label={ Text(uiText("Stacks")) })
            }
            if (matching.isEmpty()) {
                Box(Modifier.fillMaxSize(),contentAlignment=Alignment.Center) {
                    Text(uiText("No matching tabs"),color=chrome.muted,style=Design.Font.body)
                }
            } else key(privateTabs,stacks,search) {
                val state = rememberLazyGridState(initialFirstVisibleItemIndex =
                    if (stacks) 0 else matching.indexOfFirst { it.id==model.activeTabId }.coerceAtLeast(0))
                LazyVerticalGrid(GridCells.Adaptive(135.dp),state=state,modifier=Modifier.weight(1f),
                    contentPadding=PaddingValues(12.dp),horizontalArrangement=Arrangement.spacedBy(10.dp),
                    verticalArrangement=Arrangement.spacedBy(10.dp)) {
                    val sections = if (stacks) matching.groupBy { it.stackId } else mapOf(0 to matching)
                    for ((id, members) in sections) {
                        val group = groups[id]
                        if (group != null) item(key="group-$id",span={ GridItemSpan(maxLineSpan) }) {
                            Row(Modifier.fillMaxWidth(), verticalAlignment=Alignment.CenterVertically) {
                                val color = Design.Brand.stackColorForIdOrIndex(id,group.colorIndex)
                                Box(Modifier.size(12.dp).background(color,MaterialTheme.shapes.small))
                                Text(group.name,Modifier.weight(1f).padding(start=8.dp),maxLines=1,
                                    overflow=TextOverflow.Ellipsis,style=Design.Font.body)
                                IconButton(onClick={ model.newTab(isPrivate=privateTabs,stackId=id) }) {
                                    Icon(Icons.Default.Add,stringResource(R.string.stack_new_tab),tint=chrome.icon)
                                }
                            }
                        }
                        items(members,key={ it.id }) { tab -> TabCard(model,tab) }
                    }
                }
            }
        }
    }
}

@Composable
private fun TabCard(model: BrowserModel, tab: Tab) {
    val chrome = Design.chrome()
    val active = model.activeTabId == tab.id
    val host = remember(tab.url) { Uri.parse(tab.url).host.orEmpty() }
    val title = model.tabControls.display(tab).ifBlank { host.ifBlank { stringResource(R.string.new_tab_title) } }
    // Only read the existing bounded in-memory cache. No WebView lookups or tab wakeups.
    val preview = if (model.settings.keepSnapshots && !tab.isPrivate) model.tabControls.preview(tab) else null
    Surface(Modifier.fillMaxWidth().semantics { selected=active },shape=MaterialTheme.shapes.medium,
        color=chrome.sheet,border=androidx.compose.foundation.BorderStroke(if (active) 2.dp else 1.dp,
            if (active) chrome.accent else chrome.divider)) {
        Column(Modifier.clickable { model.selectTab(tab.id) }) {
            Row(Modifier.fillMaxWidth().padding(start=10.dp),verticalAlignment=Alignment.CenterVertically) {
                Text(title, Modifier.weight(1f), style=Design.Font.body,color=chrome.text,maxLines=2,overflow=TextOverflow.Ellipsis)
                IconButton(onClick={ model.closeTab(tab.id) }) {
                    Icon(Icons.Default.Close,stringResource(R.string.cd_close_tab)+" "+title,
                        modifier=Modifier.size(18.dp),tint=chrome.icon)
                }
            }
            Box(Modifier.fillMaxWidth().aspectRatio(1.25f).background(chrome.hover),contentAlignment=Alignment.Center) {
                when {
                    tab.isPrivate -> Icon(Icons.Default.Lock,uiText("Private"),Modifier.size(32.dp),tint=chrome.muted)
                    preview != null -> Image(preview.asImageBitmap(),null,Modifier.fillMaxSize(),
                        alignment=Alignment.TopCenter,contentScale=ContentScale.Crop)
                    else -> FaviconTile(tab.url,title)
                }
                if (tab.sleeping) Text(uiText("Sleeping"),Modifier.align(Alignment.BottomStart)
                    .padding(6.dp).background(chrome.toolbar,MaterialTheme.shapes.small).padding(4.dp),
                    style=Design.Font.caption,color=chrome.text)
                if (tab.isLoading) LinearProgressIndicator(Modifier.fillMaxWidth().align(Alignment.BottomCenter),color=chrome.accent)
            }
        }
    }
}
