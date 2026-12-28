package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.toggleable
import androidx.compose.ui.semantics.Role
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.ArrowDownward
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.savePickedFilter

@Composable
internal fun ElementPicker(model: BrowserModel, tab: GribbleEngineBox.Tab, mode: ElementMode) {
    val view = model.engine.webViewForTab(tab.id) ?: return
    val host = elementHost(tab.url,tab.isPrivate) ?: return
    val zap = mode == ElementMode.Zap
    val block = mode == ElementMode.Block
    val undoKey = remember(view, mode) { java.util.UUID.randomUUID().toString() }
    var hidden by remember(view, mode) { mutableIntStateOf(0) }
    var path by remember { mutableStateOf(emptyList<ElementMatch>()) }
    var previewing by remember { mutableStateOf(true) }
    var level by remember { mutableIntStateOf(0) }
    val choice = path.getOrNull(level)?.rule
    val removing = choice != null && mode.isStyle && choice in model.settings.rulesFor(host)
    fun show(rule: ElementRule?) {
        if (mode.isStyle) ElementStyles.preview(view,tab.url,model.settings.rulesFor(host),rule)
        else ElementStyles.apply(view,tab.url,listOfNotNull(rule),true)
    }
    var message by remember { mutableStateOf(uiText("Tap an element to preview. Drag to scroll.")) }
    var atTop by remember { mutableStateOf(false) }
    var request by remember { mutableIntStateOf(0) }
    fun current() = model.picking == mode && model.activeTabId == tab.id &&
        model.activeTab?.url == tab.url && model.engine.webViewForTab(tab.id) === view &&
        view.url == tab.url && !tab.isPrivate && view.settings.javaScriptEnabled
    fun dismiss() {
        request++
        model.picking = null
    }
    fun preview(index: Int) {
        if (!current()) return dismiss()
        previewing = true
        level = index
        val match = path.getOrNull(index)
        message = when {
            match == null -> uiText("Try a different element.")
            match.count == 1 -> uiText("1 match · %1", match.rule.selector)
            else -> uiText("%1 matches · %2", match.count, match.rule.selector)
        }
        show(match?.rule)
    }
    DisposableEffect(view,mode) {
        onDispose {
            request++
            if (model.engine.webViewForTab(tab.id) === view) {
                if (zap) ElementStyles.finishZap(view,undoKey) else show(null)
            }
            if (model.picking == mode) model.picking = null
        }
    }
    BackHandler { dismiss() }
    Box(Modifier.fillMaxSize()) {
        Box(Modifier.matchParentSize()
            .pointerInput(view) {
                detectDragGestures { change, delta ->
                    change.consume()
                    view.scrollBy(-delta.x.toInt(),-delta.y.toInt())
                }
            }
            .pointerInput(view) {
                detectTapGestures { point ->
                    if (!current()) return@detectTapGestures dismiss()
                    if (zap) {
                        atTop = point.y > size.height / 2
                        ElementStyles.zap(view,tab.url,undoKey,point.x/size.width,point.y/size.height) { changed ->
                            if (changed && current()) hidden++
                        }
                        return@detectTapGestures
                    }
                    val ticket = ++request
                    show(null)
                    path = emptyList()
                    message = uiText("Checking element…")
                    atTop = point.y > size.height / 2
                    ElementStyles.hit(view,tab.url,point.x/size.width,point.y/size.height,mode) { hits ->
                        if (ticket == request && current()) {
                            path = hits
                            preview(0)
                        }
                    }
                }
            })
        Surface(Modifier.align(if (atTop) Alignment.TopCenter else Alignment.BottomCenter)
            .padding(8.dp).fillMaxWidth(),shape=RoundedCornerShape(16.dp),shadowElevation=6.dp) {
            Column(Modifier.padding(horizontal=14.dp,vertical=8.dp)) {
                if (zap) {
                    Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
                        Text(mode.label,Modifier.weight(1f),style=MaterialTheme.typography.titleSmall)
                        TextButton(enabled=hidden>0,onClick={
                            if (!current()) return@TextButton dismiss()
                            ElementStyles.undoZap(view,tab.url,undoKey)
                            hidden--
                        }) { Text(uiText("Undo")) }
                        Button(onClick=::dismiss) { Text(uiText("Done")) }
                    }
                    Text(uiText("Tap elements to hide them. Drag to scroll."),style=MaterialTheme.typography.bodySmall)
                    return@Column
                }
                Text(mode.label,style=MaterialTheme.typography.titleMedium)
                Text(host,style=MaterialTheme.typography.labelMedium)
                Text(message,maxLines=2,overflow=TextOverflow.Ellipsis,style=MaterialTheme.typography.bodySmall)
                if (choice != null) PreviewSwitch(previewing,if (block) uiText("Highlight matches") else uiText("Preview style")) { enabled ->
                    if (!current()) dismiss()
                    else {
                        previewing = enabled
                        show(choice.takeIf { enabled })
                    }
                }
                Row(Modifier.fillMaxWidth(),horizontalArrangement=Arrangement.End) {
                    if (path.size > 1) {
                        IconButton(onClick={ preview(level+1) },enabled=level<path.lastIndex) {
                            Icon(Icons.Default.ArrowUpward,uiText("Select parent"))
                        }
                        IconButton(onClick={ preview(level-1) },enabled=level>0) {
                            Icon(Icons.Default.ArrowDownward,uiText("Return to child"))
                        }
                        Spacer(Modifier.weight(1f))
                    }
                    TextButton(onClick=::dismiss) { Text(uiText("Cancel")) }
                    Button(enabled=choice!=null && previewing,onClick={
                        val rule = choice ?: return@Button
                        if (!current()) return@Button dismiss()
                        try {
                            if (block) model.savePickedFilter(tab.id,tab.url,host,"$host##${rule.selector}")
                            else {
                                model.settings.changeRule(host,rule,!removing)
                                model.engine.refreshElementStyles()
                            }
                            dismiss()
                        } catch (error: IllegalArgumentException) {
                            message = error.message.orEmpty()
                        }
                    }) { Text(if (block) uiText("Save filter") else if (removing) uiText("Remove") else uiText("Save")) }
                }
            }
        }
    }
}

@Composable
internal fun PreviewSwitch(previewing: Boolean, label: String = uiText("Preview style"), change: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth().toggleable(value=previewing,role=Role.Switch,onValueChange=change)
        .heightIn(min=48.dp),verticalAlignment=Alignment.CenterVertically) {
        Text(label,Modifier.weight(1f),style=MaterialTheme.typography.bodyMedium)
        Switch(checked=previewing,onCheckedChange=null)
    }
}
