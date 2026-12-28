package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.hoverable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsHoveredAsState
import androidx.compose.foundation.Image
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.material.icons.filled.PushPin
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.sizeIn
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowRight
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.engine.GribbleEngineBox
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.FaviconTile

/**
 * Tab-stack section chrome shared by the phone tabs sheet and the tablet tab
 * rail (design §2 Tabs — list/rail sections, not desktop accordion).
 *
 * Quiet, no missing info: grouping is **stacks first (engine creation order),
 * then unstacked tabs** under `stack_unstacked`. When there are no stacks the
 * list is flat with no section labels. All actions call [BrowserModel]; this
 * file never touches JNI or engine command methods directly.
 */

/** Thin Open Clank stack-color edge (left of a stack header). */
@Composable
fun StackColorEdge(color: Color, modifier: Modifier = Modifier) {
    Box(
        modifier = modifier
            .width(Design.Space.xs)
            .fillMaxHeight()
            .background(color),
    )
}

/**
 * Stack header: color edge, name, tab count, collapse chevron, overflow
 * (rename / new tab in stack / ungroup / close stack). The name row and the
 * chevron both toggle collapse; the chevron carries the collapse/expand
 * content description so TalkBack names the action.
 */
@Composable
fun StackSectionHeader(
    stack: GribbleEngineBox.Stack,
    model: BrowserModel,
    modifier: Modifier = Modifier,
) {
    val chrome = Design.chrome()
    val stackColor = Design.Brand.stackColorForIdOrIndex(stack.id, stack.colorIndex)
    val stackLabel = stringResource(R.string.cd_stack_item, stack.name)
    val collapseLabel = stringResource(R.string.stack_collapse)
    val expandLabel = stringResource(R.string.stack_expand)
    val menuLabel = stringResource(R.string.cd_menu)
    val renameLabel = stringResource(R.string.stack_rename)
    val newTabInStackLabel = stringResource(R.string.stack_new_tab)
    val ungroupLabel = stringResource(R.string.stack_ungroup)
    val closeStackLabel = stringResource(R.string.stack_close)
    val countLabel = stringResource(R.string.tab_count, stack.tabCount)
    val toggleLabel = if (stack.collapsed) expandLabel else collapseLabel

    var menuExpanded by remember { mutableStateOf(false) }
    var renaming by remember { mutableStateOf(false) }

    if (renaming) {
        RenameStackDialog(
            initialName = stack.name,
            onConfirm = { name ->
                model.renameStack(stack.id, name)
                renaming = false
            },
            onDismiss = { renaming = false },
        )
    }

    Row(
        modifier = modifier
            .fillMaxWidth()
            .heightIn(min = Design.Size.hitMin),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        StackColorEdge(color = stackColor, modifier = Modifier.height(Design.Size.hitMin))
        Row(
            modifier = Modifier
                .weight(1f)
                .height(Design.Size.hitMin)
                .clickable { model.setStackCollapsed(stack.id, !stack.collapsed) }
                .padding(start = Design.Space.sm, end = Design.Space.xs)
                .semantics { contentDescription = stackLabel },
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (stack.collapsed && model.tabs.any { it.stackId == stack.id && model.engine.audio.audible(it.id) })
                Icon(Icons.AutoMirrored.Filled.VolumeUp,uiText("Playing audio"),Modifier.size(20.dp),tint=chrome.accent)
            Text(
                text = stack.name,
                style = Design.Font.label,
                color = chrome.text,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f, fill = false),
            )
            Spacer(modifier = Modifier.width(Design.Space.sm))
            Text(
                text = countLabel,
                style = Design.Font.caption,
                color = chrome.muted,
            )
        }
        IconButton(
            onClick = { model.setStackCollapsed(stack.id, !stack.collapsed) },
            modifier = Modifier
                .size(Design.Size.hitMin)
                .semantics { contentDescription = toggleLabel },
        ) {
            Icon(
                imageVector = if (stack.collapsed) {
                    Icons.AutoMirrored.Filled.KeyboardArrowRight
                } else {
                    Icons.Filled.KeyboardArrowDown
                },
                contentDescription = null,
                tint = chrome.icon,
            )
        }
        IconButton(
            onClick = { menuExpanded = true },
            modifier = Modifier
                .size(Design.Size.hitMin)
                .semantics { contentDescription = menuLabel },
        ) {
            Icon(Icons.Filled.MoreVert, contentDescription = null, tint = chrome.icon)
        }
        DropdownMenu(
            expanded = menuExpanded,
            onDismissRequest = { menuExpanded = false },
        ) {
            DropdownMenuItem(
                text = { Text(renameLabel, style = Design.Font.body, color = chrome.text) },
                onClick = {
                    menuExpanded = false
                    renaming = true
                },
                modifier = Modifier.heightIn(min = Design.Size.hitMin),
            )
            DropdownMenuItem(
                text = { Text(newTabInStackLabel, style = Design.Font.body, color = chrome.text) },
                onClick = {
                    menuExpanded = false
                    model.newTabInStack(stack.id)
                },
                modifier = Modifier.heightIn(min = Design.Size.hitMin),
            )
            DropdownMenuItem(
                text = { Text(ungroupLabel, style = Design.Font.body, color = chrome.text) },
                onClick = {
                    menuExpanded = false
                    model.closeStack(stack.id, ungroup = true)
                },
                modifier = Modifier.heightIn(min = Design.Size.hitMin),
            )
            DropdownMenuItem(
                text = { Text(closeStackLabel, style = Design.Font.body, color = chrome.text) },
                onClick = {
                    menuExpanded = false
                    model.closeStack(stack.id, ungroup = false)
                },
                modifier = Modifier.heightIn(min = Design.Size.hitMin),
            )
        }
    }
}

@OptIn(androidx.compose.foundation.ExperimentalFoundationApi::class)
@Composable
fun BrowserTabRow(
    tab: GribbleEngineBox.Tab,
    isSelected: Boolean,
    onSelect: () -> Unit,
    onClose: () -> Unit,
    modifier: Modifier = Modifier,
    rail: Boolean=false,
    model: BrowserModel,
) {
    val chrome = Design.chrome()
    val prefs = model.settings
    val controls = model.tabControls
    val pinned = tab.id in controls.pins
    val selecting = controls.selection.isNotEmpty()
    val checked = tab.id in controls.selection
    val title = (if (model.engine.audio.muted(tab.id)) uiText("Muted · ") else "") + (if (tab.isPrivate) uiText("No history · ") else "") +
        controls.display(tab).ifBlank { tab.url.ifBlank { stringResource(R.string.new_tab_title) } }
    if (controls.editingAddress == tab.id) {
        InlineTabAddress(model,tab,modifier.fillMaxWidth())
        return
    }
    val unread = model.showsUnread(tab.id)
    val mixed = model.mixedEngines
    val showUrl = !prefs.compactTabs && tab.title.isNotEmpty() && tab.url.isNotEmpty() && !(pinned && prefs.hidePinnedTitles)
    val tabLabel = stringResource(R.string.cd_tab_item, title) + (if (unread) uiText(", Unread") else "") + if (tab.sleeping) uiText(", Sleeping") else ""
    val closeLabel = stringResource(R.string.cd_close_tab)
    var actionsOpen by remember { mutableStateOf(false) }
    val interaction = remember { MutableInteractionSource() }
    val hovered by interaction.collectIsHoveredAsState()
    val close = !selecting && (prefs.closeButtons=="always" || (prefs.closeButtons=="selected-or-hover" && (isSelected || hovered)))
    val closeButton: @Composable () -> Unit = {
        IconButton(onClick=onClose,modifier=Modifier.size(Design.Size.hitMin)) {
            Icon(Icons.Filled.Close,"$closeLabel $title",tint=chrome.icon)
        }
    }
    val shape = RoundedCornerShape(Design.corner(Design.Size.cornerMd))
    Column(modifier.fillMaxWidth().clip(shape)
        .alpha(if (tab.sleeping && prefs.dimSleepingTabs) .65f else 1f)
        .unreadMarker(if (unread) prefs.unreadStyle else null,chrome.accent)
        .background(if (checked) chrome.accent.copy(alpha=.15f) else if (isSelected) chrome.toolbar else Color.Transparent)
        .then(if (isSelected) Modifier.border(1.dp,chrome.accent,shape) else Modifier)
        .hoverable(interaction)
        .combinedClickable(onClick=onSelect,onDoubleClick=tabDoubleAction(model,tab.id),onLongClick={
            if (prefs.multiSelect) controls.toggle(tab.id) else actionsOpen=true
        }).semantics {
            contentDescription=tabLabel
            if (mixed) stateDescription=tab.engineName
            selected=if (selecting) checked else isSelected
        }) {
        Row(Modifier.fillMaxWidth().heightIn(min=Design.Size.hitMin)
            .padding(horizontal=6.dp,vertical=if (prefs.compactTabs) 0.dp else Design.Space.sm),
            verticalAlignment=Alignment.CenterVertically,horizontalArrangement=Arrangement.spacedBy(6.dp)) {
            if (selecting) Checkbox(checked,onCheckedChange=null)
            if (close && prefs.closeSide=="left") closeButton()
            val preview = if (prefs.thumbnails) controls.preview(tab) else null
            val handle=if (rail && prefs.dragTiles) LocalTabDrag.current.handle(tab.id,rail=true).sizeIn(minWidth=32.dp,minHeight=40.dp) else Modifier
            Box(handle,contentAlignment=Alignment.Center) {
                when {
                    model.engine.audio.audible(tab.id) -> Icon(Icons.AutoMirrored.Filled.VolumeUp,uiText("Playing audio"),Modifier.size(22.dp),tint=chrome.accent)
                    tab.sleeping -> Text(if (prefs.reducedEmojis) "zZ" else "💤",
                        style=Design.Font.comic(16,FontWeight.SemiBold),color=chrome.muted)
                    tab.isLoading && prefs.tabLoading=="favicon-spinner" ->
                        CircularProgressIndicator(Modifier.size(22.dp),strokeWidth=2.dp)
                    preview!=null -> Image(preview.asImageBitmap(),null,Modifier.size((prefs.thumbnailHeight.toInt()*1.35f).dp,
                        prefs.thumbnailHeight.toInt().dp).clip(shape),contentScale=ContentScale.Crop)
                    else -> Box(contentAlignment=Alignment.Center) {
                        FaviconTile(url=tab.url,title=tab.title)
                        if (tab.isLoading && prefs.tabLoading=="favicon-progress")
                            CircularProgressIndicator(Modifier.size(28.dp),strokeWidth=2.dp)
                    }
                }
            }
            if (pinned) Icon(Icons.Filled.PushPin,uiText("Pinned"),Modifier.size(16.dp),tint=chrome.accent)
            Column(Modifier.weight(1f)) {
                if (!pinned || !prefs.hidePinnedTitles)
                    Text(title,style=Design.Font.comic(14,if (isSelected) FontWeight.SemiBold else FontWeight.Normal),
                        color=chrome.text,maxLines=1,overflow=TextOverflow.Ellipsis)
                else if (tab.isPrivate) Text(uiText("No history"),style=Design.Font.caption,color=chrome.muted)
                if (showUrl) {
                    val subtitle = if (mixed) "${tab.engineName} · ${tab.url}" else tab.url
                    Text(subtitle,style=Design.Font.caption,color=chrome.muted,maxLines=1,overflow=TextOverflow.Ellipsis)
                }
            }
            if (mixed && !showUrl) {
                Text(tab.engineName,style=Design.Font.caption,color=chrome.muted)
            }
            if (close && prefs.closeSide=="right") closeButton()
            if (!selecting) Box {
                IconButton(onClick={actionsOpen=true},modifier=Modifier.size(Design.Size.hitMin)) {
                    Icon(Icons.Filled.MoreVert,uiText("Tab menu for %1", title),tint=chrome.icon)
                }
                TabStackActionsMenu(model,tab,actionsOpen,{actionsOpen=false})
            }
        }
        HoverPreview(model,tab,hovered && !actionsOpen,side=!model.showTabsSheet)
        if (tab.isLoading && prefs.tabLoading=="progress-bar") LinearProgressIndicator(Modifier.fillMaxWidth())
    }
}

/**
 * Per-tab stack actions (desktop tab context menu subset): move to another
 * stack, move to new stack, remove from stack.
 */
@Composable
fun TabStackActionsMenu(
    model: BrowserModel,
    tab: GribbleEngineBox.Tab,
    expanded: Boolean,
    onDismiss: () -> Unit,
) {
    val chrome = Design.chrome()
    DropdownMenu(expanded = expanded, onDismissRequest = onDismiss) {
        if (model.settings.hoverPreview) DropdownMenuItem(text={Text(uiText("Preview tab"))},onClick={
            onDismiss()
            model.tabControls.previewing=tab.id
        })
        val tiles=LocalTabDrag.current.tiles
        for (vertical in listOf(false,true)) {
            if (tiles.canPlace(tab.id,vertical)) {
                DropdownMenuItem(text={Text(if (vertical) uiText("Tile below") else uiText("Tile beside"))},onClick={
                    onDismiss()
                    if (tiles.canPlace(tab.id,vertical))
                        model.dropTile(tab.id,model.activeTabId,vertical,drag=false)
                })
            }
        }
        DropdownMenuItem(text={Text(uiText("Rename tab"))},onClick={onDismiss();model.tabControls.renaming=tab.id})
        val pinned = tab.id in model.tabControls.pins
        DropdownMenuItem(text={ Text(if (pinned) uiText("Unpin tab") else uiText("Pin tab")) },
            onClick={onDismiss(); model.tabControls.pin(tab.id,!pinned)})
        val audio = model.engine.audio
        if (tab.native || audio.supported) DropdownMenuItem(text={ Text(if (audio.muted(tab.id)) uiText("Unmute tab") else uiText("Mute tab")) },
            onClick={
                onDismiss()
                audio.setMuted(tab.id, !audio.muted(tab.id))
                model.saveSession()
            })
        DropdownMenuItem(text={ Text(uiText("Duplicate tab")) },enabled=!tab.native || tab.url.startsWith("https://"),onClick={onDismiss();model.duplicateTab(tab.id)})
        if (model.settings.multiSelect) DropdownMenuItem(text={ Text(uiText("Select tabs")) },
            onClick={onDismiss();model.tabControls.toggle(tab.id)})
        DropdownMenuItem(text={ Text(uiText("Close tab")) },onClick={onDismiss();model.closeTab(tab.id)})
        if (tab.stackId != 0) {
            DropdownMenuItem(
                text = { Text(stringResource(R.string.stack_remove_tab), style = Design.Font.body, color = chrome.text) },
                onClick = {
                    model.removeTabFromStack(tab.id)
                    onDismiss()
                },
            )
        }
        DropdownMenuItem(
            text = { Text(stringResource(R.string.stack_move_tab), style = Design.Font.body, color = chrome.text) },
            onClick = {
                model.moveTabToNewStack(tab.id)
                onDismiss()
            },
        )
        for (s in model.stacks) {
            if (s.id == tab.stackId) continue
            DropdownMenuItem(
                text = { Text(s.name.ifEmpty { stringResource(R.string.stacks_title) }, style = Design.Font.body, color = chrome.text) },
                onClick = {
                    model.moveTabToStack(tab.id, s.id)
                    onDismiss()
                },
            )
        }
    }
}

/** Small muted section label ("Tab stacks", "Unstacked"). */
@Composable
fun StackSectionLabel(text: String, modifier: Modifier = Modifier) {
    val chrome = Design.chrome()
    Text(
        text = text,
        style = Design.Font.label,
        color = chrome.muted,
        modifier = modifier.padding(
            horizontal = Design.Space.md,
            vertical = Design.Space.sm,
        ),
    )
}

/**
 * Rename dialog. Confirm applies through [onConfirm]; dismiss cancels. Empty
 * input is sent through unchanged (the engine stores an empty name).
 */
@Composable
fun RenameStackDialog(
    initialName: String,
    onConfirm: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    val chrome = Design.chrome()
    val nameHint = stringResource(R.string.stack_name_hint)
    val renameLabel = stringResource(R.string.stack_rename)
    val doneLabel = stringResource(R.string.done)
    val focus = remember { FocusRequester() }
    var name by remember(initialName) { mutableStateOf(TextFieldValue(initialName,TextRange(0,initialName.length))) }
    fun save() { if (name.text.isNotBlank()) onConfirm(name.text.trim()) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            Text(renameLabel, style = Design.Font.subtitle, color = chrome.text)
        },
        text = {
            BasicTextField(
                keyboardOptions = KeyboardOptions(imeAction=ImeAction.Done),
                keyboardActions = KeyboardActions(onDone={save()}),
                value = name,
                onValueChange = { name = it },
                singleLine = true,
                textStyle = Design.Font.body.copy(color = chrome.text),
                decorationBox = { inner ->
                    if (name.text.isEmpty()) {
                        Text(nameHint, style = Design.Font.body, color = chrome.muted)
                    }
                    inner()
                },
                modifier = Modifier
                    .fillMaxWidth()
                    .focusRequester(focus)
                    .semantics { contentDescription = nameHint },
            )
            LaunchedEffect(focus) { focus.requestFocus() }
        },
        dismissButton = { TextButton(onClick=onDismiss) { Text(stringResource(R.string.cancel)) } },
        confirmButton = {
            TextButton(onClick = ::save,enabled=name.text.isNotBlank()) {
                Text(doneLabel, style = Design.Font.body, color = chrome.text)
            }
        },
    )
}

/**
 * Lazy-list content: every stack as a collapsible section (in [stacks] order),
 * then unstacked tabs under `stack_unstacked`. With no stacks the tabs are a
 * flat list and the section labels are omitted.
 */
fun LazyListScope.tabStackSections(
    stacks: List<GribbleEngineBox.Stack>,
    tabs: List<GribbleEngineBox.Tab>,
    model: BrowserModel,
    tabRow: @Composable (GribbleEngineBox.Tab) -> Unit,
) {
    if (stacks.isEmpty()) {
        items(tabs, key = { "tab-${it.id}" }) { tab ->
            tabRow(tab)
        }
        return
    }

    item(key = "stacks-title") {
        StackSectionLabel(text = stringResource(R.string.stacks_title))
    }
    stacks.forEach { stack ->
        item(key = "stack-${stack.id}") {
            StackSectionHeader(stack = stack, model = model)
        }
        if (!stack.collapsed) {
            val members = tabs.filter { it.stackId == stack.id }
            items(members, key = { "tab-${it.id}" }) { tab ->
                tabRow(tab)
            }
        }
    }

    val unstacked = tabs.filter { it.stackId == 0 }
    if (unstacked.isNotEmpty()) {
        item(key = "unstacked-title") {
            StackSectionLabel(text = stringResource(R.string.stack_unstacked))
        }
        items(unstacked, key = { "tab-${it.id}" }) { tab ->
            tabRow(tab)
        }
    }
}
