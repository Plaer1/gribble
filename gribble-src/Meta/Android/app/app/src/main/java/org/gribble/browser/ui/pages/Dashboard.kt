package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.focusable
import androidx.compose.ui.focus.focusRequester

import androidx.compose.foundation.*
import androidx.compose.foundation.gestures.detectDragGesturesAfterLongPress
import androidx.compose.material.icons.automirrored.filled.OpenInNew
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.staggeredgrid.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.toArgb
import org.gribble.browser.design.contrast
import org.gribble.browser.ui.shared.sceneBase
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.repeatOnLifecycle
import org.gribble.browser.data.*
import org.gribble.browser.design.Design
import org.gribble.browser.engine.FilterLists
import org.gribble.browser.engine.GribbleFilter
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

@Composable
private fun androidx.compose.foundation.layout.RowScope.QuickTile(
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    label: String,
    onClick: () -> Unit,
) {
    val chrome = Design.chrome()
    Column(
        Modifier
            .weight(1f)
            .height(72.dp)
            .background(chrome.toolbar, androidx.compose.foundation.shape.RoundedCornerShape(Design.Size.cornerMd))
            .clickable(onClick = onClick)
            .padding(Design.Space.sm),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Icon(icon, contentDescription = label, tint = chrome.icon)
        Spacer(Modifier.height(Design.Space.xs))
        Text(label, style = Design.Font.caption, color = chrome.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

internal fun dashboardInk(preferred: Color, base: Color): Color = when {
    contrast(preferred, base) >= 4.5f -> preferred
    contrast(Color.White, base) > contrast(Color.Black, base) -> Color.White
    else -> Color.Black
}

@Composable
fun NewTabPage(model: BrowserModel) {
    org.gribble.browser.ui.shared.Backdrop(model,Modifier.fillMaxSize())
    val chrome = Design.chrome()
    val prefs = model.settings
    val base = remember(prefs.background, chrome.page) {
        sceneBase(org.json.JSONObject(prefs.background), chrome.page)
    }
    val privateTab = model.activeTab?.isPrivate ?: model.privateSession
    val widgets = if (model.activeTab == null) emptyList() else prefs.widgets.filter { it.visible(prefs,privateTab) }
    val favorites = remember(prefs.favoriteSource,prefs.favoriteFolder,prefs.customFavorites,prefs.favoriteEntries,model.library.bookmarks) {
        prefs.favorites(model.library.bookmarks)
    }
    val full = StaggeredGridItemSpan.FullLine
    key(model.activeTabId) {
        val pageFocus = remember { androidx.compose.ui.focus.FocusRequester() }
        org.gribble.browser.ui.shared.NewPageFocus(model, model.activeTabId) { pageFocus.requestFocus() }
        val grid = rememberLazyStaggeredGridState()
        var gridOrigin by remember { mutableStateOf(Offset.Zero) }
        var dropTarget by remember { mutableStateOf<Widget?>(null) }
        BoxWithConstraints(Modifier.fillMaxSize().focusRequester(pageFocus).focusable(),contentAlignment=Alignment.TopCenter) {
            val columns = if (maxWidth >= 680.dp) 2 else 1
            LazyVerticalStaggeredGrid(StaggeredGridCells.Fixed(columns),state=grid,
                modifier=Modifier.widthIn(max=1060.dp).fillMaxSize().onGloballyPositioned { gridOrigin=it.positionInRoot() },
                contentPadding=PaddingValues(Design.Space.lg),
                verticalItemSpacing=Design.Space.md,
                horizontalArrangement=Arrangement.spacedBy(Design.Space.md)) {
                item("heading",span=full) {
                    Column {
                        Row(verticalAlignment=Alignment.CenterVertically) {
                            Text(uiText("Gribble"),Modifier.weight(1f),style=Design.Font.comic(30,FontWeight.Bold),color=dashboardInk(chrome.text,base))
                            IconButton(onClick=model::editDashboard) {
                                Icon(Icons.Default.Tune,uiText("Customize dashboard"),tint=dashboardInk(chrome.icon,base))
                            }
                        }
                        if (privateTab && model.activeTab != null) Text(if (model.engine.isolatedSessions)
                            uiText("History off. Cookies and site storage are separate from regular tabs.")
                            else uiText("History off. This WebView shares cookies and site storage with regular tabs."),
                            color=dashboardInk(chrome.muted,base),style=Design.Font.bodySmall)
                    }
                }
                item("shortcuts",span=full) {
                    Row(Modifier.fillMaxWidth(),horizontalArrangement=Arrangement.spacedBy(10.dp)) {
                        QuickTile(Icons.Filled.Bookmark,uiText("Bookmarks")) { model.open(ChromePage.Bookmarks) }
                        QuickTile(Icons.Filled.History,uiText("History")) { model.open(ChromePage.History) }
                        QuickTile(Icons.Filled.Settings,uiText("Settings")) { model.showSettings() }
                    }
                }
                if (prefs.searchDashboard) item("search",span=full) {
                    org.gribble.browser.ui.shared.SearchField(model,true)
                }
                if (prefs.showBookmarksOnNewTab && favorites.isNotEmpty()) item("favorites",span=full) {
                    LazyRow(horizontalArrangement=Arrangement.spacedBy(8.dp)) {
                        items(favorites) { site ->
                            Surface(onClick={
                                when (val page = dashboardPages[site.url]) {
                                    ChromePage.Settings -> model.showSettings()
                                    null -> model.openUrl(site.url)
                                    else -> model.open(page)
                                }
                            },shape=RoundedCornerShape(Design.corner(14.dp)),color=chrome.toolbar) {
                                Row(Modifier.padding(12.dp),verticalAlignment=Alignment.CenterVertically) {
                                    Icon(Icons.Default.Star,null,tint=Design.Brand.gold,modifier=Modifier.size(18.dp))
                                    Spacer(Modifier.width(6.dp))
                                    Text(site.title,Modifier.widthIn(max=160.dp),maxLines=1,overflow=TextOverflow.Ellipsis,color=chrome.text)
                                }
                            }
                        }
                    }
                }
                widgets.forEachIndexed { i,widget ->
                    item(widget.name,span=if (widget.full(prefs)) full else StaggeredGridItemSpan.SingleLane) {
                        val visible by remember(grid,widget) {
                            derivedStateOf { grid.layoutInfo.visibleItemsInfo.any { it.key == widget.name } }
                        }
                        var handleOrigin by remember { mutableStateOf(Offset.Zero) }
                        val handle = Modifier.onGloballyPositioned { handleOrigin=it.positionInRoot() }
                            .pointerInput(grid,widget,widgets) {
                                var point = Offset.Zero
                                detectDragGesturesAfterLongPress(
                                    onDragStart={ point=handleOrigin-gridOrigin+it; dropTarget=widget },
                                    onDragCancel={dropTarget=null},
                                    onDragEnd={
                                        dropTarget?.let { prefs.moveWidget(widget,it) }
                                        dropTarget=null
                                    }
                                ) { change, delta ->
                                    change.consume()
                                    point += delta
                                    val target = grid.layoutInfo.visibleItemsInfo.firstOrNull {
                                        val x = point.x - it.offset.x - grid.layoutInfo.beforeContentPadding
                                        val y = point.y - it.offset.y - grid.layoutInfo.beforeContentPadding
                                        x in 0f..it.size.width.toFloat() && y in 0f..it.size.height.toFloat()
                                    }
                                    dropTarget=widgets.find { it.name == target?.key }
                                }
                            }
                        WidgetCard(model,widgets,i,handle,dropTarget==widget) {
                            when(widget) {
                                Widget.Clock -> DashboardClock()
                                Widget.Notes -> DashboardNotes(model,privateTab)
                                Widget.Resources -> ResourcesCard(model,visible)
                                Widget.Stacks -> StackCard(model,privateTab)
                                Widget.Blocking -> BlockingCard(model,visible)
                                Widget.Weather -> WeatherCard(model,visible)
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun WidgetCard(model: BrowserModel, widgets: List<Widget>, index: Int, handle: Modifier, highlight: Boolean, content: @Composable () -> Unit) {
    val c = Design.chrome()
    val widget = widgets[index]
    val prefs = model.settings
    var open by remember { mutableStateOf(false) }
    val shape = RoundedCornerShape(Design.corner(16.dp))
    Column(Modifier.fillMaxWidth().background(c.toolbar.copy(alpha=.95f),shape)
        .then(if (highlight) Modifier.border(2.dp,c.accent,shape) else Modifier)
        .padding(start=16.dp,end=12.dp,bottom=14.dp)) {
        Row(verticalAlignment=Alignment.CenterVertically) {
            Text(widget.title,Modifier.weight(1f),style=Design.Font.comic(17,FontWeight.SemiBold),color=c.accent)
            if (widgets.size > 1) Icon(Icons.Default.DragIndicator,uiText("Hold and drag to move %1", widget.title),
                handle.size(48.dp).padding(13.dp),tint=c.muted)
            Box {
                IconButton(onClick={open=true}) { Icon(Icons.Default.MoreHoriz,uiText("Options for %1", widget.title),tint=c.icon) }
                DropdownMenu(expanded=open,onDismissRequest={open=false}) {
                    DropdownMenuItem(text={Text(uiText("Move up"))},enabled=index>0,onClick={
                        open=false
                        prefs.moveWidget(widget,widgets[index-1])
                    })
                    DropdownMenuItem(text={Text(uiText("Move down"))},enabled=index<widgets.lastIndex,onClick={
                        open=false
                        prefs.moveWidget(widget,widgets[index+1])
                    })
                    DropdownMenuItem(text={Text(if(widget.full(prefs)) uiText("Make half width") else uiText("Make full width"))},
                        onClick={open=false;widget.resize(prefs)})
                    DropdownMenuItem(text={Text(uiText("Hide widget"))},onClick={open=false;widget.toggle.set(prefs,false)})
                    DropdownMenuItem(text={Text(uiText("Customize dashboard"))},onClick={open=false;model.editDashboard()})
                }
            }
        }
        content()
    }
}

@Composable
private fun DashboardClock() {
    val c = Design.chrome()
    AndroidView(factory={android.widget.TextClock(it)},update={it.setTextColor(c.text.toArgb());it.textSize=31f})
    AndroidView(factory={android.widget.TextClock(it).apply {
        val date = android.text.format.DateFormat.getBestDateTimePattern(java.util.Locale.getDefault(),"EEEEMMMMd")
        format12Hour=date
        format24Hour=date
    }},update={it.setTextColor(c.muted.toArgb());it.textSize=15f})
}

@Composable
private fun DashboardNotes(model: BrowserModel, privateTab: Boolean) {
    val prefs = model.settings
    val saved = if (privateTab) model.transientNotes else prefs.notes
    var draft by remember(privateTab, saved) { mutableStateOf(saved) }
    OutlinedTextField(draft,{ value ->
        draft=value
        if (value.toByteArray().size <= 16384) {
            if (privateTab) model.transientNotes=value else prefs.notes=value
        }
    },Modifier.fillMaxWidth(),minLines=3,maxLines=8,
        placeholder={Text(if (privateTab) uiText("Until the last no-history tab closes") else uiText("Write a note on this device"))})
    if (draft != saved) Note(uiText("Over 16 KiB. Shorten your draft before leaving this card to save it."))
}

@Composable
private fun StackCard(model: BrowserModel,privateTab: Boolean) {
    val stacks = model.stacks.mapNotNull { stack ->
        val tab = model.dashboardStackTab(stack.id,privateTab) ?: return@mapNotNull null
        val count = model.tabs.count { it.stackId == stack.id && it.isPrivate == privateTab }
        Triple(stack,tab,count)
    }
    if (stacks.isEmpty()) Note(uiText("No stacks open in this browsing mode."))
    stacks.forEach { (stack,tab,count) ->
        Row(Modifier.fillMaxWidth().heightIn(min=48.dp).clickable { model.selectTab(tab) },
            verticalAlignment=Alignment.CenterVertically) {
            Text(stack.name,Modifier.weight(1f),color=Design.chrome().text)
            Note(if (count == 1) uiText("1 tab") else uiText("%1 tabs", count))
            Icon(Icons.AutoMirrored.Filled.OpenInNew,uiText("Open last active tab"),Modifier.padding(start=8.dp),tint=Design.chrome().icon)
        }
    }
}

@Composable
private fun BlockingCard(model: BrowserModel,visible: Boolean) {
    val prefs = model.settings
    val subscriptions = remember(prefs.subscriptions) { FilterLists.saved(prefs.subscriptions).count { it.enabled } }
    var count by remember { mutableIntStateOf(GribbleFilter.count.get()) }
    if (visible) LaunchedEffect(Unit) {
        while (true) {
            model.engine.regularNativeTabs.forEach { it.readBlockingCount() }
            count=GribbleFilter.count.get()
            kotlinx.coroutines.delay(5000)
        }
    }
    Column(Modifier.fillMaxWidth().clickable { model.showBlockingSettings() }) {
        Text(if (model.contentBlocking) uiText("%1 blocked in WebView", count) else uiText("Blocking is off"),
            style=Design.Font.title,color=Design.chrome().text)
        if (model.contentBlocking && model.tabs.any { it.native })
            model.engine.regularNativeTabs.mapNotNull { it.blocked }.takeIf { it.isNotEmpty() }?.let { Note(uiText("%1 blocked in open Gribble tabs", it.sum())) }
        Note(if (subscriptions == 1) uiText("1 active subscription") else uiText("%1 active subscriptions", subscriptions))
    }
}

private data class Usage(val elapsed: Long, val cpu: Long, val heap: Long)

@Composable
private fun ResourcesCard(model: BrowserModel, visible: Boolean) {
    var history by remember { mutableStateOf(emptyList<Usage>()) }
    val lifecycle = androidx.lifecycle.compose.LocalLifecycleOwner.current.lifecycle
    if (visible) LaunchedEffect(lifecycle) {
        lifecycle.repeatOnLifecycle(androidx.lifecycle.Lifecycle.State.RESUMED) {
            while (true) {
                val runtime = Runtime.getRuntime()
                val sample = Usage(android.os.SystemClock.elapsedRealtime(),android.os.Process.getElapsedCpuTime(),
                    (runtime.totalMemory()-runtime.freeMemory())/1048576L)
                history = (history.takeIf { it.isEmpty() || sample.elapsed - it.last().elapsed < 12500 }.orEmpty() + sample).takeLast(120)
                kotlinx.coroutines.delay(5000)
            }
        }
    }
    val c = Design.chrome()
    val usage = history.zipWithNext { a,b -> 100f * (b.cpu-a.cpu) / (b.elapsed-a.elapsed).coerceAtLeast(1) }
    val cpu = usage.lastOrNull()?.let { "${it.toInt()}%" } ?: "…"
    Column(Modifier.fillMaxWidth().clickable { model.open(ChromePage.TaskManager) }) {
        Text(uiText("%1 MiB heap · %2 CPU", history.lastOrNull()?.heap ?: 0, cpu),style=Design.Font.title,color=c.text)
        Canvas(Modifier.fillMaxWidth().height(52.dp).padding(vertical=6.dp)) {
            val scale = usage.maxOrNull()?.coerceAtLeast(100f) ?: 100f
            val step = size.width/119
            drawLine(c.divider,androidx.compose.ui.geometry.Offset(0f,size.height),androidx.compose.ui.geometry.Offset(size.width,size.height))
            usage.forEachIndexed { i,value ->
                val x = size.width-(usage.size-i)*step
                drawLine(c.accent,androidx.compose.ui.geometry.Offset(x,size.height),
                    androidx.compose.ui.geometry.Offset(x,size.height*(1-value/scale)),step*.85f)
            }
        }
        Note(uiText("Browser process · CPU per core · 5 s samples"))
        val loaded = model.loadedTabCount
        Note(uiText("%1 of %2 tabs loaded", loaded, model.tabs.size))
    }
}
