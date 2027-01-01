package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.*
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsHoveredAsState
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material.icons.automirrored.filled.VolumeOff
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.ui.FaviconTile
import org.gribble.browser.design.Design
import org.gribble.browser.engine.GribbleEngineBox.Stack
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.model.BrowserModel

internal sealed interface StripEntry {
    val key: String
    data class Group(val stack: Stack, val members: List<Tab>): StripEntry { override val key = "group-${stack.id}" }
    data class Page(val tab: Tab): StripEntry { override val key = "page-${tab.id}" }
}

internal data class StripRows(val primary: List<StripEntry>, val secondary: List<StripEntry.Page>)

internal fun stripRows(stacks: List<Stack>, ordered: List<Tab>, active: Int, mode: String): StripRows {
    val groups = ordered.groupBy { it.stackId }
    val primary = mutableListOf<StripEntry>()
    var secondary = emptyList<StripEntry.Page>()
    for (stack in stacks) {
        val members = groups[stack.id].orEmpty()
        primary.add(StripEntry.Group(stack,members))
        when (mode) {
            "compact" -> Unit
            "two-level" -> if (members.any { it.id == active }) secondary = members.map { StripEntry.Page(it) }
            else -> for (tab in members)
                if (!stack.collapsed || tab.id == active) primary.add(StripEntry.Page(tab))
        }
    }
    groups[0].orEmpty().forEach { primary.add(StripEntry.Page(it)) }
    return StripRows(primary,secondary)
}

internal fun stripWidths(available: Float, count: Int, maximum: Int?, compact: Boolean,
                         fixed: Boolean, activeMinimum: Int, reserveClose: Boolean = false): Pair<Float, Float> {
    val ceiling = minOf(available, maximum?.toFloat() ?: available)
    val preferred = minOf(ceiling, if (compact) 152f else 184f)
    val selected = minOf(activeMinimum.toFloat(), ceiling)
    val floor = if (reserveClose) 32f else 16f
    fun fit(gap: Float): Float {
        val room = available - gap * (count - 1).coerceAtLeast(0)
        val equal = room / count.coerceAtLeast(1)
        return if (count > 1 && selected > equal) (room - selected) / (count - 1) else equal
    }
    val spaced = fit(4f)
    val remaining = if (spaced < 60f) minOf(60f,fit(0f)) else spaced
    val width = minOf(ceiling, maxOf(if (fixed) preferred else floor,remaining))
    return width to maxOf(width,selected)
}

@Composable
internal fun HorizontalTabs(model: BrowserModel, wide: Boolean) {
    val chrome = Design.chrome()
    val prefs = model.settings
    val controls = model.tabControls
    val drag = LocalTabDrag.current
    val rows = stripRows(model.stacks,controls.strip,model.activeTabId,prefs.stackPresentation)
    Column(Modifier.fillMaxWidth().background(chrome.strip)) {
        if (!model.showTabsSheet) {
            SelectionActions(model)
            BackHandler(enabled = controls.selection.isNotEmpty()) { controls.clearSelection() }
        }
        val stack = model.activeTab?.stackId ?: 0
        val groupFocused = prefs.stackPresentation != "accordion" && stack != 0
        val focused = if (groupFocused) "group-$stack" else "page-${model.activeTabId}"
        StripRow(model,drag,rows.primary,focused,wide)
        if (rows.secondary.isNotEmpty()) {
            key(stack) { StripRow(model,drag,rows.secondary,"page-${model.activeTabId}",false,stack) }
        }
    }
}

@Composable
private fun StripRow(model: BrowserModel, drag: StackDrag, entries: List<StripEntry>, focused: String, showActions: Boolean, stackId: Int = 0) {
    val chrome = Design.chrome()
    val prefs = model.settings
    val controls = model.tabControls
    val active = model.activeTabId
    val list = rememberLazyListState()
    Row(Modifier.fillMaxWidth().padding(4.dp),verticalAlignment = Alignment.CenterVertically) {
        BoxWithConstraints(Modifier.weight(1f)) {
            val (normal, selected) = stripWidths(maxWidth.value,entries.size,
                prefs.maximumTabWidth.toIntOrNull()?.takeIf { prefs.limitTabWidth },prefs.compactTabs,
                prefs.tabOverflow == "fixed-width-scroll",prefs.activeMinimum.toInt(),prefs.reserveTabCloseSpace)
            val alignment = when (prefs.horizontalAlignment) {
                "center" -> Alignment.CenterHorizontally
                "right" -> androidx.compose.ui.AbsoluteAlignment.Right
                else -> androidx.compose.ui.AbsoluteAlignment.Left
            }
            val index = entries.indexOfFirst { it.key == focused }
            val editing = controls.editingAddress.takeUnless { model.showTabsSheet }
            val editorWidth = minOf(maxWidth,300.dp)
            val activeWidth = if (editing==active) editorWidth else selected.dp
            val offset = with(androidx.compose.ui.platform.LocalDensity.current) { ((maxWidth-activeWidth)/2).roundToPx() }
            val order = entries.map { it.key }
            LaunchedEffect(active,order,offset,normal,focused) {
                if (index<0) return@LaunchedEffect
                // Ungroup and selection can arrive together. Let LazyRow replace the old
                // keyed items before asking its next measure to reveal the new selection.
                withFrameNanos { }
                list.requestScrollToItem(index,-offset.coerceAtLeast(0))
            }
            LazyRow(Modifier.fillMaxWidth().tabWheel(model,true),state=list,horizontalArrangement=Arrangement.spacedBy(if (normal <= 60f) 0.dp else 4.dp,alignment)) {
                items(entries,key={it.key}) { entry ->
                    Box(drag.destination(entry,chrome.accent)) {
                        when (entry) {
                            is StripEntry.Page -> StripTab(model,drag,entry.tab,when (entry.tab.id) {
                                editing -> editorWidth.value
                                active -> selected
                                else -> normal
                            })
                            is StripEntry.Group -> StackStripHeader(model,entry,if (entry.key == focused) selected else normal)
                        }
                    }
                }
            }
        }
        IconButton(onClick={model.newTab(stackId=stackId)}) {
            Icon(Icons.Default.Add,stringResource(if (stackId == 0) R.string.cd_new_tab else R.string.stack_new_tab),tint=chrome.icon)
        }
        if (showActions) {
            IconButton(onClick={controls.capture();model.showTabsSheet=true}) {
                Icon(Icons.Default.Tab,stringResource(R.string.cd_tabs),tint=chrome.icon)
            }
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun StripTab(model: BrowserModel, drag: StackDrag, tab: Tab, width: Float) {
    val chrome = Design.chrome()
    val prefs = model.settings
    val controls = model.tabControls
    val active = model.activeTabId == tab.id
    val selecting = controls.selection.isNotEmpty()
    val checked = tab.id in controls.selection
    val pinned = tab.id in controls.pins
    val muted = model.engine.audio.muted(tab.id)
    val audible = model.engine.audio.audible(tab.id)
    if (controls.editingAddress == tab.id && !model.showTabsSheet) {
        InlineTabAddress(model,tab,Modifier.width(width.dp))
        return
    }
    val title = controls.display(tab).ifBlank { tab.url.ifBlank { stringResource(R.string.new_tab_title) } }
    val unread = model.showsUnread(tab.id)
    val label = stringResource(R.string.cd_tab_item,title) + (if (unread) uiText(", Unread") else "") + (if (tab.isPrivate) uiText(", No history") else "") +
        (if (muted) uiText(", Muted") else "") + (if (pinned) uiText(", Pinned") else "") + (if (tab.sleeping) uiText(", Sleeping") else "")
    val interactions = remember { MutableInteractionSource() }
    val hovered by interactions.collectIsHoveredAsState()
    val close = width >= 32 && !selecting && (prefs.closeButtons=="always" || (prefs.closeButtons=="selected-or-hover" && (active || hovered)))
    var menu by remember { mutableStateOf(false) }
    val closeWidth = (width - 16f).coerceIn(16f,44f)
    val closeButton: @Composable () -> Unit = {
        IconButton(onClick={model.closeTab(tab.id)},modifier=Modifier.width(closeWidth.dp).height(44.dp)) {
            Icon(Icons.Default.Close,stringResource(R.string.cd_close_tab)+" "+title,Modifier.size(18.dp),tint=chrome.icon)
        }
    }
    val shape = MaterialTheme.shapes.medium
    Box(Modifier.width(width.dp).height(48.dp).clip(shape)
        .alpha(if (tab.sleeping && prefs.dimSleepingTabs) .65f else 1f)
        .unreadMarker(if (unread) prefs.unreadStyle else null,chrome.accent)
        .background(when { checked -> chrome.accent.copy(alpha=.22f); active -> chrome.toolbar; hovered -> chrome.hover; else -> Color.Transparent })
        .then(if (active) Modifier.border(1.dp,chrome.accent,shape) else Modifier)
        .hoverable(interactions)
        .combinedClickable(onClick={ controls.tap(tab.id) },onDoubleClick=tabDoubleAction(model,tab.id),onLongClick={ if (prefs.multiSelect) controls.toggle(tab.id) else menu=true })
        .semantics { contentDescription=label; selected=if (selecting) checked else active
            customActions=listOf(CustomAccessibilityAction(uiText("Tab menu")) { menu=true; true }) }) {
        Row(Modifier.fillMaxSize(),verticalAlignment=Alignment.CenterVertically) {
            if (close && prefs.closeSide=="left") closeButton()
            val space = width - if (close) closeWidth else 0f
            val preview = if (prefs.thumbnails && space>=132) controls.preview(tab) else null
            if (space >= 32) Spacer(Modifier.width(4.dp))
            val icon = if (space < 32) Modifier.width(space.dp) else Modifier.widthIn(min=28.dp)
            Box(Modifier.then(drag.handle(tab.id)).then(icon).fillMaxHeight(),contentAlignment=Alignment.Center) {
                when {
                    selecting -> Icon(if (checked) Icons.Default.CheckBox else Icons.Default.CheckBoxOutlineBlank,null,tint=chrome.accent)
                    audible -> Icon(Icons.AutoMirrored.Filled.VolumeUp,uiText("Playing audio"),Modifier.size(20.dp),tint=chrome.accent)
                    tab.isLoading && prefs.tabLoading in listOf("favicon-spinner","favicon-progress") ->
                        CircularProgressIndicator(Modifier.size(20.dp),strokeWidth=2.dp)
                    tab.isPrivate -> Icon(Icons.Default.HistoryToggleOff,null,Modifier.size(20.dp),tint=chrome.accent)
                    tab.sleeping -> Text(if (prefs.reducedEmojis) "zZ" else "💤",style=Design.Font.caption,color=chrome.muted)
                    muted -> Icon(Icons.AutoMirrored.Filled.VolumeOff,null,Modifier.size(20.dp),tint=chrome.icon)
                    pinned -> Icon(Icons.Default.PushPin,null,Modifier.size(20.dp),tint=chrome.accent)
                    preview != null -> Image(preview.asImageBitmap(),null,Modifier.size(50.dp,prefs.thumbnailHeight.toInt().dp),
                        contentScale=ContentScale.Crop)
                    else -> FaviconTile(tab.url,tab.title)
                }
            }
            Box(Modifier.weight(1f).padding(horizontal=4.dp)) {
                if (space >= 60 && !(pinned && prefs.hidePinnedTitles))
                    Text(title,style=Design.Font.comic(14,if (active) FontWeight.SemiBold else FontWeight.Normal),
                        maxLines=1,overflow=TextOverflow.Ellipsis,color=chrome.text)
            }
            if (!selecting && space >= 148) IconButton(onClick={menu=true},modifier=Modifier.size(44.dp)) {
                Icon(Icons.Default.MoreVert,uiText("Tab menu for %1", title),Modifier.size(18.dp),tint=chrome.icon)
            }
            if (close && prefs.closeSide=="right") closeButton()
        }
        if (tab.isLoading && prefs.tabLoading=="progress-bar")
            LinearProgressIndicator(Modifier.fillMaxWidth().align(Alignment.BottomCenter))
        HoverPreview(model,tab,hovered && !menu)
        TabStackActionsMenu(model,tab,menu,{menu=false})
    }
}
