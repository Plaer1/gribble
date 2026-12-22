package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

@OptIn(ExperimentalFoundationApi::class)
@Composable
internal fun StackStripHeader(model: BrowserModel, entry: StripEntry.Group, width: Float) {
    val chrome = Design.chrome()
    val stack = entry.stack
    val members = entry.members
    val audible = members.any { model.engine.audio.audible(it.id) }
    val mode = model.settings.stackPresentation
    val controls = model.tabControls
    val inline = mode == "accordion"
    val current = members.firstOrNull { it.id == model.activeTabId }
    val focused = !inline && current != null
    val recent = controls.latest(members.map { it.id }.toSet())
    val preferred = current ?: members.firstOrNull { it.id == recent } ?: members.firstOrNull()
    var picker by remember(stack.id,mode) { mutableStateOf(false) }
    val color = Design.Brand.stackColorForIdOrIndex(stack.id,stack.colorIndex)
    val caption = if (mode == "compact" && preferred != null) {
        when {
            preferred.isPrivate -> uiText("No history")
            model.settings.hidePinnedTitles && preferred.id in controls.pins -> uiText("Pinned")
            else -> controls.display(preferred).ifBlank { preferred.url.ifBlank { stringResource(R.string.new_tab_title) } }
        }
    } else null
    val shape = MaterialTheme.shapes.small
    val label = uiText("Stack: %1", stack.name)
    Row(Modifier.width(width.dp).height(48.dp).clip(shape)
        .background(color.copy(alpha=if (focused) .28f else .16f))
        .then(if (focused) Modifier.border(1.dp,chrome.accent,shape) else Modifier)
        .combinedClickable(onClick={
            when {
                preferred == null || controls.selection.isNotEmpty() && !inline -> picker=true
                inline -> model.setStackCollapsed(stack.id,!stack.collapsed)
                current != null -> picker=true
                else -> model.selectTab(preferred.id)
            }
        },onLongClick={ picker=true })
        .semantics {
            contentDescription=label
            stateDescription=listOfNotNull(uiText("%1 tabs", members.size),caption).joinToString(", ")
            selected=focused
        }.padding(horizontal=if (width < 60) 0.dp else 6.dp),
        verticalAlignment=Alignment.CenterVertically,horizontalArrangement=Arrangement.spacedBy(4.dp)) {
        if (audible) {
            Icon(Icons.AutoMirrored.Filled.VolumeUp,uiText("Playing audio"),Modifier.size(18.dp),tint=chrome.accent)
            if (width < 60) return@Row
        } else if (width < 60) {
            Icon(if (!inline) Icons.Default.Folder else if (stack.collapsed) Icons.Default.Add else Icons.Default.Remove,
                null,Modifier.fillMaxWidth().height(16.dp),tint=color)
            return@Row
        }
        if (!audible && width >= 108) Icon(when {
            !inline -> Icons.Default.Folder
            stack.collapsed -> Icons.Default.Add
            else -> Icons.Default.Remove
        }, if (inline) stringResource(if (stack.collapsed) R.string.stack_expand else R.string.stack_collapse) else null,
            Modifier.size(18.dp),tint=color)
        Column(Modifier.weight(1f)) {
            Text(stack.name,style=if (caption == null) MaterialTheme.typography.bodyMedium else Design.Font.caption,
                color=chrome.text,maxLines=1,overflow=TextOverflow.Ellipsis)
            if (caption != null) Text(caption,style=MaterialTheme.typography.labelMedium,
                color=chrome.text,maxLines=1,overflow=TextOverflow.Ellipsis)
        }
        Text(members.size.toString(),style=Design.Font.caption,color=chrome.text)
    }
    if (picker) {
        LaunchedEffect(controls.pending,controls.renaming,controls.namingStack,controls.previewing,model.showTabsSheet) {
            if (controls.pending != null || controls.renaming != null || controls.namingStack != null || controls.previewing != null || model.showTabsSheet) picker=false
        }
        Dialog(onDismissRequest={picker=false}) {
            Surface(shape=MaterialTheme.shapes.large,color=chrome.page,contentColor=chrome.text) {
                Column(Modifier.fillMaxWidth().padding(12.dp)) {
                    Row(verticalAlignment=Alignment.CenterVertically) {
                        Text(stack.name,Modifier.weight(1f),style=MaterialTheme.typography.titleMedium,
                            maxLines=1,overflow=TextOverflow.Ellipsis)
                        IconButton(onClick={picker=false;model.newTabInStack(stack.id)}) {
                            Icon(Icons.Default.Add,uiText("New tab in %1", stack.name))
                        }
                        IconButton(onClick={picker=false}) { Icon(Icons.Default.Close,uiText("Dismiss stack")) }
                    }
                    if (members.isEmpty()) Text(uiText("No tabs in this stack"),Modifier.padding(12.dp))
                    LazyColumn(Modifier.weight(1f,fill=false)) {
                        items(members,key={it.id}) { tab ->
                            BrowserTabRow(tab,tab.id == model.activeTabId,onSelect={
                                if (controls.selection.isEmpty()) {
                                    picker=false
                                    model.selectTab(tab.id)
                                } else controls.toggle(tab.id)
                            },onClose={model.closeTab(tab.id)},model=model)
                        }
                    }
                }
            }
        }
    }
}
