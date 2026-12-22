package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.*
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.model.BrowserModel

internal fun tabDoubleAction(model: BrowserModel, id: Int): (() -> Unit)? {
    if (model.tabControls.selection.isNotEmpty()) return null
    if (!model.settings.inlineTabAddress && model.settings.doubleTapTab=="ignore") return null
    return { model.tabControls.doubleTap(id) }
}

@Composable
internal fun RenameTab(model: BrowserModel) {
    val controls = model.tabControls
    val id = controls.renaming ?: return
    val tab = model.tabs.firstOrNull { it.id == id } ?: return
    val initial = controls.display(tab).ifBlank { tab.url }.take(256)
    var value by remember(id) { mutableStateOf(TextFieldValue(initial,TextRange(0,initial.length))) }
    fun dismiss() { controls.renaming = null }
    fun commit() { controls.rename(id,value.text); dismiss() }
    AlertDialog(onDismissRequest=::dismiss,title={Text(uiText("Rename tab"))},text={
        OutlinedTextField(value,{ if (it.text.length<=256) value=it },singleLine=true,
            label={Text(uiText("Tab name"))},supportingText={Text(uiText("Clear the name to use the page title."))},
            keyboardOptions=KeyboardOptions(imeAction=ImeAction.Done),keyboardActions=KeyboardActions(onDone={commit()}))
    },confirmButton={TextButton(onClick=::commit) { Text(uiText("Save")) }},
        dismissButton={TextButton(onClick=::dismiss) { Text(uiText("Cancel")) }})
}

@Composable
internal fun InlineTabAddress(model: BrowserModel, tab: Tab, modifier: Modifier) {
    val chrome = Design.chrome()
    val controls = model.tabControls
    val focus = remember { FocusRequester() }
    val initial = tab.url.takeIf { it.startsWith("https://") }.orEmpty()
    var value by remember(tab.id) { mutableStateOf(TextFieldValue(initial,TextRange(0,initial.length))) }
    fun cancel() { if (controls.editingAddress == tab.id) controls.editingAddress = null }
    DisposableEffect(tab.id,tab.stackId) { onDispose { cancel() } }
    BackHandler { cancel() }
    Row(modifier.height(48.dp).background(chrome.fieldFocused,MaterialTheme.shapes.small),
        verticalAlignment=Alignment.CenterVertically) {
        BasicTextField(value,{value=it},Modifier.weight(1f).padding(start=6.dp).focusRequester(focus)
            .semantics { contentDescription=uiText("Edit tab address") },
            singleLine=true,textStyle=Design.Font.body.copy(color=chrome.text),cursorBrush=SolidColor(chrome.accent),
            keyboardOptions=KeyboardOptions(keyboardType=KeyboardType.Uri,imeAction=ImeAction.Go),
            keyboardActions=KeyboardActions(onGo={controls.submitTabAddress(tab.id,value.text)}),
            decorationBox={ inner ->
                if (value.text.isEmpty()) Text(uiText("Search or enter address"),style=Design.Font.body,color=chrome.muted,maxLines=1)
                inner()
            })
        IconButton(onClick=::cancel,modifier=Modifier.size(44.dp)) {
            Icon(Icons.Default.Close,uiText("Cancel tab address"),tint=chrome.icon)
        }
    }
    LaunchedEffect(tab.id) { focus.requestFocus() }
}
