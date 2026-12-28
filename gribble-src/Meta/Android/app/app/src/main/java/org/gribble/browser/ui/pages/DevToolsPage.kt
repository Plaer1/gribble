package org.gribble.browser.ui.pages

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.engine.AndroidWebEngine
import org.gribble.browser.englishStringResource as stringResource
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.uiText
import org.json.JSONTokener

@Composable
fun DevToolsPage(model: BrowserModel) {
    val tab = model.activeTab
    key(model.activeTabId, tab?.url, tab?.isLoading) {
        DevToolsContent(model, model.activeTabId)
    }
}

@Composable
private fun DevToolsContent(model: BrowserModel, tabId: Int) {
    val chrome = Design.chrome()
    val view = model.engine.webViewForTab(tabId)
    val available = view?.settings?.javaScriptEnabled == true
    val unavailable = uiText("JavaScript and DOM snapshots require a WebView tab with JavaScript enabled.")
    var logs by remember { mutableStateOf(model.engine.consoleSnapshot(tabId)) }
    var script by remember { mutableStateOf("document.title") }
    var result by remember { mutableStateOf("") }
    var snapshot by remember { mutableStateOf<String?>(null) }
    var history by remember { mutableStateOf(emptyList<String>()) }
    var historyOpen by remember { mutableStateOf(false) }
    var request by remember { mutableIntStateOf(0) }
    val code = Design.Font.bodySmall.copy(fontFamily = FontFamily.Monospace)

    fun refresh() {
        logs = model.engine.consoleSnapshot(tabId)
    }

    PageScaffold(
        title = stringResource(R.string.devtools_title),
        onBack = model::closePage,
        model = model,
        actions = {
            IconButton(onClick = ::refresh) {
                Icon(Icons.Filled.Refresh, stringResource(R.string.devtools_refresh), tint = chrome.icon)
            }
            IconButton(onClick = {
                request++
                model.engine.clearConsole(tabId)
                refresh()
                result = ""
                history = emptyList()
            }) {
                Icon(Icons.Filled.Delete, uiText("Clear console"), tint = chrome.icon)
            }
        },
    ) {
        LazyColumn(
            Modifier.fillMaxSize().imePadding().padding(horizontal = Design.Space.md),
            contentPadding = PaddingValues(vertical = Design.Space.sm),
            verticalArrangement = Arrangement.spacedBy(Design.Space.sm),
        ) {
            item {
                Text(model.activeTab?.url.orEmpty(), color = chrome.muted, style = Design.Font.caption,
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
                if (!available) Note(unavailable)
                OutlinedTextField(
                    script, { script = it }, Modifier.fillMaxWidth(),
                    enabled = available, minLines = 2, maxLines = 6, textStyle = code,
                    label = { Text(stringResource(R.string.devtools_eval)) },
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedBorderColor = chrome.accent, unfocusedBorderColor = chrome.separator,
                        focusedTextColor = chrome.text, unfocusedTextColor = chrome.text,
                    ),
                )
                Row(Modifier.horizontalScroll(rememberScrollState()), verticalAlignment = Alignment.CenterVertically) {
                    Button(enabled = available && script.isNotBlank(), onClick = {
                        val ticket = ++request
                        history = (listOf(script) + history.filterNot { it == script }).take(30)
                        result = ""
                        if (!model.devToolsEval(tabId, script) { value ->
                            if (request != ticket) return@devToolsEval
                            refresh()
                            result = if (value == "null") uiText("null or no return value. Check the console for errors.")
                                else value.take(8192) + if (value.length > 8192) " …" else ""
                        }) result = unavailable
                    }) { Text(stringResource(R.string.devtools_run)) }
                    Box {
                        IconButton(enabled = history.isNotEmpty(), onClick = { historyOpen = true }) {
                            Icon(Icons.Filled.History, uiText("Command history"))
                        }
                        DropdownMenu(historyOpen, onDismissRequest = { historyOpen = false }) {
                            history.forEach { command ->
                                DropdownMenuItem(text = {
                                    Text(command, style = code, maxLines = 2, overflow = TextOverflow.Ellipsis)
                                }, onClick = { script = command; historyOpen = false })
                            }
                        }
                    }
                    TextButton(enabled = available, onClick = {
                        val ticket = ++request
                        snapshot = null
                        result = ""
                        if (!model.domSnapshot(tabId) { value ->
                            if (request != ticket) return@domSnapshot
                            snapshot = runCatching { JSONTokener(value).nextValue() as? String }.getOrNull()
                            if (snapshot == null) result = uiText("No document available")
                        }) result = unavailable
                    }) { Text(stringResource(R.string.devtools_dom), color = chrome.text) }
                }
                if (result.isNotEmpty()) SelectionContainer { Text(result, style = code, color = chrome.text) }
            }
            snapshot?.let { html ->
                item(key = "snapshot") { Snapshot(html) { snapshot = null } }
            }
            item {
                Text(stringResource(R.string.devtools_console) + " (${logs.size})",
                    style = Design.Font.label, color = chrome.muted)
            }
            items(logs.asReversed()) { entry -> ConsoleRow(entry) }
        }
    }
}

@Composable
private fun ConsoleRow(entry: AndroidWebEngine.ConsoleEntry) {
    val chrome = Design.chrome()
    val clipboard = LocalClipboardManager.current
    var expanded by remember(entry) { mutableStateOf(false) }
    Row(Modifier.fillMaxWidth().background(chrome.field), verticalAlignment = Alignment.Top) {
        Column(Modifier.weight(1f).clickable { expanded = !expanded }.padding(Design.Space.sm)) {
            if (entry.level > 0) Text(if (entry.level == 2) uiText("Error") else uiText("Warning"),
                style = Design.Font.label, color = if (entry.level == 2 && chrome.isDark) Design.Brand.coral else chrome.accent)
            Text(entry.message, style = Design.Font.caption.copy(fontFamily = FontFamily.Monospace),
                color = chrome.text, maxLines = if (expanded) Int.MAX_VALUE else 2, overflow = TextOverflow.Ellipsis)
        }
        IconButton(onClick = { expanded = !expanded }) {
            Icon(if (expanded) Icons.Filled.ExpandLess else Icons.Filled.ExpandMore,
                if (expanded) uiText("Collapse") else uiText("Expand"), tint = chrome.icon)
        }
        IconButton(onClick = { clipboard.setText(AnnotatedString(entry.message)) }) {
            Icon(Icons.Filled.ContentCopy, uiText("Copy"), tint = chrome.icon)
        }
    }
}

@Composable
private fun Snapshot(raw: String, close: () -> Unit) {
    val chrome = Design.chrome()
    val html = remember(raw) { raw.take(AndroidWebEngine.SNAPSHOT_LIMIT).dropLastWhile { it.isHighSurrogate() } }
    var query by remember { mutableStateOf("") }
    var index by remember(html, query) { mutableIntStateOf(0) }
    val matches = remember(html, query) { SnapshotMatches(html, query) }
    val count = matches.count
    val page = matches.page(index)
    Column(Modifier.fillMaxWidth().background(chrome.field).padding(Design.Space.sm)) {
        if (html.length < raw.length) Note(uiText("Snapshot truncated to %1 characters", html.length))
        Field(uiText("Search HTML"), query) { query = it.take(256) }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(if (count == 0) uiText("No matches") else "${index + 1} / $count",
                Modifier.weight(1f), color = chrome.muted, style = Design.Font.caption)
            IconButton(enabled = count > 1, onClick = { index = (index + count - 1) % count }) {
                Icon(Icons.Filled.KeyboardArrowUp, stringResource(R.string.find_previous))
            }
            IconButton(enabled = count > 1, onClick = { index = (index + 1) % count }) {
                Icon(Icons.Filled.KeyboardArrowDown, stringResource(R.string.find_next))
            }
            IconButton(onClick = close) { Icon(Icons.Filled.Close, uiText("Close")) }
        }
        SelectionContainer {
            Text(buildAnnotatedString {
                append(page.text)
                page.match?.let {
                    addStyle(SpanStyle(background = chrome.accent, color = chrome.toolbar), it, it + query.length)
                }
            }, color = chrome.text, style = Design.Font.caption.copy(fontFamily = FontFamily.Monospace))
        }
    }
}
