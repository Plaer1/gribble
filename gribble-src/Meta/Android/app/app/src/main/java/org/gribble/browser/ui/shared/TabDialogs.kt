package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.*
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.material.icons.automirrored.filled.VolumeOff
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.PointerEventType
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import kotlinx.coroutines.flow.drop
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.ui.FaviconTile
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

@Composable
internal fun CycleButton(model: BrowserModel) {
    IconButton(onClick={model.tabControls.begin(false)},enabled=model.tabs.isNotEmpty()) {
        Icon(Icons.Default.SwapHoriz,uiText("Tab cycler"),tint=Design.chrome().icon)
    }
}

@Composable
internal fun SelectionActions(model: BrowserModel) {
    val controls=model.tabControls
    if (controls.selection.isEmpty()) return
    Row(Modifier.fillMaxWidth().padding(horizontal=6.dp),verticalAlignment=Alignment.CenterVertically) {
        Text("${controls.selection.size}",Modifier.weight(1f),color=Design.chrome().text)
        IconButton(onClick=controls::selectAll) { Icon(Icons.Default.SelectAll,uiText("Select all tabs")) }
        IconButton(onClick=controls::groupSelected) { Icon(Icons.Default.Layers,uiText("Stack selection")) }
        IconButton(onClick={controls.requestClose(controls.selection)}) { Icon(Icons.Default.Delete,uiText("Close selection")) }
        IconButton(onClick=controls::clearSelection) { Icon(Icons.Default.Close,uiText("Cancel selection")) }
    }
}

@Composable
internal fun TabDialogs(model: BrowserModel) {
    val controls=model.tabControls
    TouchPreview(model)
    RenameTab(model)
    controls.namingStack?.let { id ->
        val stack = model.stacks.firstOrNull { it.id == id }
        if (stack == null) LaunchedEffect(id) { controls.namingStack=null }
        else key(id) {
            RenameStackDialog(stack.name, onConfirm={
                model.renameStack(id,it)
                controls.namingStack=null
            }, onDismiss={controls.namingStack=null})
        }
    }
    controls.pending?.let { action ->
        AlertDialog(onDismissRequest={controls.resolveClose(false)},
            title={Text(if (action.ids.size==1) uiText("Close this tab?") else uiText("Close %1 tabs?", action.ids.size))},
            text={Text(uiText("Unsaved changes will be lost. No-history tabs cannot be reopened."))},
            confirmButton={TextButton(onClick={controls.resolveClose(true)}) { Text(uiText("Close")) }},
            dismissButton={TextButton(onClick={controls.resolveClose(false)}) { Text(uiText("Cancel")) }})
    }
    if (controls.cycle.isEmpty()) return
    val keyboard=controls.keyboard
    var query by remember { mutableStateOf("") }
    var inactive by remember { mutableStateOf(false) }
    val tabs=model.tabs.associateBy { it.id }
    val rows=controls.cycle.mapNotNull { tabs[it] }.filter {
        (!inactive || controls.inactive(it.id)) &&
            (controls.display(it).ifBlank { uiText("New tab") }.contains(query,true) || it.url.contains(query,true))
    }
    val state=rememberLazyListState()
    val c=Design.chrome()
    val selected=rows.indexOfFirst { it.id==controls.highlight }
    LaunchedEffect(selected) { if (!model.settings.albumCover && selected>=0) state.scrollToItem(selected) }
    @Composable fun body() {
        Column(Modifier.fillMaxWidth().padding(16.dp),verticalArrangement=Arrangement.spacedBy(8.dp)) {
            Text(uiText("Tab cycler"),style=Design.Font.title)
            if (keyboard) Text(uiText("Release Ctrl to switch · Esc to cancel"))
            else {
                OutlinedTextField(query,{query=it},Modifier.fillMaxWidth(),singleLine=true,label={Text(uiText("Search tabs"))})
                if (!model.settings.albumCover && model.settings.cyclePreview) Text(uiText("Hold a tab to preview it."),style=Design.Font.caption,color=c.muted)
                FilterChip(inactive,{inactive=!inactive},{Text(uiText("Inactive · %1 days", model.settings.inactiveDays))})
            }
            val preview = rows.getOrNull(selected)?.let(controls::preview)
            if (!model.settings.albumCover && model.settings.cyclePreview && preview!=null)
                Image(preview.asImageBitmap(),uiText("Page preview"),Modifier.fillMaxWidth().height(112.dp))
            if (rows.isEmpty()) Text(uiText("No matching tabs"))
            else if (model.settings.albumCover) {
                AlbumCovers(model,rows,selected.coerceAtLeast(0),Modifier.weight(1f,fill=false))
            } else LazyColumn(Modifier.fillMaxWidth().weight(1f,fill=false),state=state) {
                items(rows,key={it.id}) { tab ->
                    val highlighted=tab.id==controls.highlight
                    Row(Modifier.fillMaxWidth().background(if (highlighted) c.accent.copy(alpha=.16f)
                        else androidx.compose.ui.graphics.Color.Transparent,MaterialTheme.shapes.medium)
                        .then(if (!keyboard && model.settings.cyclePreview) Modifier.pointerInput(tab.id) {
                            detectTapGestures(onLongPress={controls.pointAt(tab.id)},onTap={controls.end(tab.id)})
                        } else Modifier.clickable { controls.end(tab.id) }).padding(12.dp),verticalAlignment=Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text((if (tab.isPrivate) uiText("No history · ") else "")+controls.display(tab).ifBlank { tab.url.ifBlank { uiText("New tab") } },
                                maxLines=1,overflow=TextOverflow.Ellipsis)
                            if (tab.url.isNotBlank()) Text(tab.url,style=Design.Font.caption,maxLines=1,overflow=TextOverflow.Ellipsis)
                        }
                        if (highlighted) Icon(Icons.Default.Check,uiText("Highlighted"),tint=c.accent)
                    }
                }
            }
            if (!keyboard) TextButton(onClick={controls.end()},modifier=Modifier.align(Alignment.End)) { Text(uiText("Cancel")) }
        }
    }
    if (keyboard) {
        // Keep the activity window focused to receive the matching Ctrl key-up.
        Box(Modifier.fillMaxSize().background(androidx.compose.ui.graphics.Color.Black.copy(alpha=.42f))
            .clickable { controls.end() }.padding(24.dp),contentAlignment=Alignment.Center) {
            androidx.activity.compose.BackHandler { controls.end() }
            Surface(Modifier.widthIn(max=480.dp).heightIn(max=600.dp),shape=MaterialTheme.shapes.large) { body() }
        }
    } else androidx.compose.ui.window.Dialog(onDismissRequest={controls.end()}) {
        Surface(Modifier.heightIn(max=600.dp),shape=MaterialTheme.shapes.large) { body() }
    }
}

@Composable
private fun AlbumCovers(model: BrowserModel, rows: List<Tab>, index: Int, modifier: Modifier) {
    val controls = model.tabControls
    val chrome = Design.chrome()
    val ids = rows.map { it.id }
    val tilt = android.animation.ValueAnimator.areAnimatorsEnabled()
    val pager = rememberPagerState(initialPage = index) { rows.size }
    // Preview changes only. The existing release / tap path commits once.
    LaunchedEffect(index,ids) {
        if (pager.currentPage != index) pager.scrollToPage(index)
        controls.pointAt(ids[index])
    }
    LaunchedEffect(pager,ids) {
        snapshotFlow { pager.settledPage }.drop(1).collect { page ->
            ids.getOrNull(page)?.let(controls::pointAt)
        }
    }
    BoxWithConstraints(modifier.fillMaxWidth().heightIn(max = 320.dp)) {
        HorizontalPager(state = pager, key = { ids[it] },
            contentPadding = PaddingValues(horizontal = maxWidth * .15f),
            modifier = Modifier.fillMaxSize().pointerInput(ids) {
                var remainder = 0f
                awaitPointerEventScope {
                    while (true) {
                        val event = awaitPointerEvent(PointerEventPass.Initial)
                        if (event.type != PointerEventType.Scroll) continue
                        val change = event.changes.firstOrNull() ?: continue
                        if (change.isConsumed) continue
                        val delta = change.scrollDelta
                        remainder += if (kotlin.math.abs(delta.x) > kotlin.math.abs(delta.y)) delta.x else delta.y
                        val steps = remainder.toInt()
                        remainder -= steps
                        if (steps != 0) controls.step(steps,ids)
                        change.consume()
                    }
                }
            }) { page ->
            val tab = rows[page]
            val title = controls.display(tab).ifBlank { uiText("New tab") }
            val host = remember(tab.url) { android.net.Uri.parse(tab.url).host.orEmpty() }
            val group = model.stacks.firstOrNull { it.id == tab.stackId }?.name
            val preview = controls.preview(tab)
            val highlighted = tab.id == controls.highlight
            Surface(Modifier.fillMaxSize().graphicsLayer {
                val offset = (page - pager.currentPage - pager.currentPageOffsetFraction).coerceIn(-1f,1f)
                rotationY = if (tilt) -28f * offset else 0f
                cameraDistance = density * 32f
                scaleY = if (tilt) 1f - kotlin.math.abs(offset) * .18f else 1f
            }.padding(4.dp).semantics { selected = highlighted },
                shape = MaterialTheme.shapes.large, color = chrome.sheet,
                border = BorderStroke(2.dp,if (highlighted) chrome.accent else chrome.divider)) {
                Column(Modifier.clickable { controls.end(tab.id) }.padding(10.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        FaviconTile(tab.url,title)
                        Text(title,Modifier.weight(1f).padding(horizontal=6.dp),maxLines=1,
                            overflow=TextOverflow.Ellipsis,color=chrome.text)
                        when {
                            model.engine.audio.muted(tab.id) -> Icon(Icons.AutoMirrored.Filled.VolumeOff,uiText("Muted"),tint=chrome.icon)
                            model.engine.audio.audible(tab.id) -> Icon(Icons.AutoMirrored.Filled.VolumeUp,uiText("Playing audio"),tint=chrome.icon)
                        }
                    }
                    Box(Modifier.weight(1f).fillMaxWidth().padding(vertical=6.dp).background(chrome.hover,MaterialTheme.shapes.medium),
                        contentAlignment=Alignment.Center) {
                        when {
                            tab.isPrivate -> Icon(Icons.Default.Lock,uiText("Private"),tint=chrome.icon)
                            preview != null -> Image(preview.asImageBitmap(),null,Modifier.fillMaxSize(),
                                alignment=Alignment.TopCenter,contentScale=ContentScale.Crop)
                            else -> FaviconTile(tab.url,title)
                        }
                    }
                    Text(listOfNotNull(group?.ifBlank { uiText("Stack") }, host.ifBlank { tab.engineName }).joinToString(" · "),
                        style=Design.Font.caption,color=chrome.muted,maxLines=1,overflow=TextOverflow.Ellipsis)
                }
            }
        }
    }
}
