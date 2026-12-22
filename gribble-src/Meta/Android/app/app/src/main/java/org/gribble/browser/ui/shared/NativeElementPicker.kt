package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.savePickedFilter
import org.gribble.renderercheck.LiveSurface

@Composable
internal fun NativeElementPicker(model: BrowserModel, tab: NativeTab, view: LiveSurface,
                                         address: String, host: String, mode: ElementMode) {
    val chrome = Design.chrome()
    val code = when (mode) {
        ElementMode.Background -> 2
        ElementMode.Invert -> 3
        ElementMode.Zap -> 1
        ElementMode.Block -> 4 // Wire value zero cancels.
    }
    var previewing by remember(view,mode,address) { mutableStateOf(true) }
    var selection by remember(view,mode,address) { mutableStateOf<ElementRule?>(null) }
    var error by remember(view,mode,address) { mutableStateOf("") }
    var attempt by remember(view,mode,address) { mutableIntStateOf(0) }
    fun current() = model.picking == mode && model.activeTabId == tab.id && model.engine.nativeTabs[tab.id] === tab &&
        tab.surface === view && tab.ready && !tab.loading && tab.url == address && model.activeTab?.isPrivate == false
    fun dismiss() { model.picking = null }
    DisposableEffect(view,mode,address,attempt) {
        view.startPick(code) { source, result, selector ->
            if (current() && source == host && result == code) {
                if (!mode.isStyle) {
                    if (mode == ElementMode.Block && selector.isNotEmpty()) {
                        try {
                            model.savePickedFilter(tab.id,address,host,selector)
                        } catch (e: IllegalArgumentException) {
                            android.widget.Toast.makeText(view.context,e.message,android.widget.Toast.LENGTH_LONG).show()
                        }
                    }
                    dismiss()
                    return@startPick
                }
                selection = runCatching { ElementRule(mode,selector) }.getOrNull()
                if (selection == null) {
                    tab.refresh()
                    error = if (selector.isBlank()) uiText("No new style. Try a different element.")
                        else uiText("This selector is too complex to save.")
                }
            } else if (current()) dismiss()
        }
        onDispose {
            view.cancelPick()
            // The desktop picker writes to the temporary Hub immediately.
            // Restore the last saved snapshot even if Android leaves this screen.
            if (mode.isStyle && tab.surface === view) tab.refresh()
        }
    }
    BackHandler { dismiss() }
    Surface(Modifier.fillMaxWidth(),color = chrome.toolbar, contentColor = chrome.text) {
        Column(Modifier.padding(horizontal = 16.dp, vertical = 8.dp)) {
            if (!mode.isStyle) {
                Row(verticalAlignment = androidx.compose.ui.Alignment.CenterVertically) {
                    val zap = mode == ElementMode.Zap
                    Text(if (zap) uiText("Tap elements to hide until reload") else uiText("Tap an element to review a filter"),
                        Modifier.weight(1f),style=MaterialTheme.typography.bodyMedium)
                    TextButton(onClick = ::dismiss) { Text(if (zap) uiText("Stop") else uiText("Cancel"),color = chrome.text) }
                }
                return@Column
            }
            val rule = selection
            val removing = rule != null && rule in model.settings.rulesFor(host)
            Text(when {
                error.isNotEmpty() -> error
                rule == null -> if (code == 2) uiText("Tap an element to preview a background") else uiText("Tap an element to preview inverted colors")
                else -> "$host · ${rule.selector}"
            },maxLines = 2,overflow = TextOverflow.Ellipsis,style = MaterialTheme.typography.bodyMedium)
            if (rule != null) PreviewSwitch(previewing) { enabled ->
                if (!current()) dismiss()
                else runCatching { tab.previewElement(view,address,rule.takeIf { enabled }) }
                    .onSuccess {
                        if (it) {
                            previewing = enabled
                            error = ""
                        } else dismiss()
                    }
                    .onFailure { error = it.message ?: uiText("Unable to compare this style.") }
            }
            Row(Modifier.fillMaxWidth(),horizontalArrangement = Arrangement.End) {
                TextButton(onClick = ::dismiss) { Text(uiText("Cancel"),color = chrome.text) }
                if (rule != null || error.isNotEmpty()) TextButton(onClick = {
                    previewing = true
                    selection = null
                    error = ""
                    attempt++
                }) { Text(uiText("Pick again"),color = chrome.text) }
                if (rule != null) TextButton(enabled=previewing,onClick = {
                    if (!current()) dismiss()
                    else runCatching { model.settings.changeRule(host,rule,!removing) }
                        .onSuccess {
                            dismiss()
                            model.engine.refreshElementStyles()
                        }.onFailure { error = it.message ?: uiText("Unable to save this style.") }
                }) { Text(if (removing) uiText("Remove") else uiText("Save"),color = if (previewing) chrome.accent else chrome.disabled) }
            }
        }
    }
}
