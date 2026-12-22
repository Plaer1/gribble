package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.background
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Bookmark
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.History
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Star
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.graphics.vector.ImageVector
import org.gribble.browser.R
import org.gribble.browser.data.BookmarkItem
import org.gribble.browser.data.HistoryItem
import org.gribble.browser.ui.chromeSafeDrawing
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

/** Desktop WebUI pages (History/Downloads/Bookmarks/Settings) as mobile destinations. */
@Composable
fun ChromePageHost(model: BrowserModel) {
    when (model.openPage) {
        ChromePage.None -> Unit
        ChromePage.Bookmarks -> BookmarksPage(model)
        ChromePage.History -> HistoryPage(model)
        ChromePage.Downloads -> DownloadsPage(model)
        ChromePage.Settings -> SettingsPage(model)
        ChromePage.Help -> HelpPage(model)
        ChromePage.TabSearch -> TabSearchPage(model)
        ChromePage.TaskManager -> TaskManagerPage(model)
        ChromePage.UserScripts -> UserScriptsPage(model)
        ChromePage.DevTools -> DevToolsPage(model)
        ChromePage.Translate -> TranslatePage(model)
    }
}

@Composable
private fun TabSearchPage(model: BrowserModel) {
    var filter by remember { mutableStateOf(model.localQuery) }
    val matches = model.tabs.filter {
        (model.localTabMode==null || (it.isPrivate==model.localTabMode && it.id!=model.activeTabId)) &&
            (model.tabControls.display(it).contains(filter,true) || it.url.contains(filter,true))
    }
    PageScaffold(uiText("Search tabs"),model::closePage,model) {
        Column(Modifier.fillMaxSize().background(Design.chrome().toolbar).padding(Design.Space.md)) {
            Field(uiText("Search tabs"),filter) { filter = it }
            if (matches.isEmpty()) EmptyHint(uiText("No matching tabs"))
            LazyColumn {
                items(matches,key={it.id}) { tab ->
                    Column(Modifier.fillMaxWidth().clickable { model.selectTab(tab.id) }.padding(Design.Space.md)) {
                        Text(model.tabControls.display(tab).ifBlank { tab.url.ifBlank { uiText("New tab") } },style=Design.Font.body,color=Design.chrome().text)
                        Note(if (tab.isPrivate) uiText("No history · %1", tab.url) else tab.url)
                    }
                }
            }
        }
    }
}

@Composable
fun PageScaffold(
    title: String,
    onBack: () -> Unit,
    model: BrowserModel,
    actions: @Composable () -> Unit = {},
    content: @Composable () -> Unit,
) {
    org.gribble.browser.ui.shared.Backdrop(model, Modifier.fillMaxSize())
    androidx.activity.compose.BackHandler(onBack = onBack)
    val chrome = Design.chrome()
    Column(
        Modifier
            .fillMaxSize()
            .chromeSafeDrawing(),
    ) {
        Row(
            Modifier
                .fillMaxWidth()
                .background(chrome.toolbar)
                .height(Design.Size.toolbarHeight)
                .padding(horizontal = Design.Space.sm),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            IconButton(onClick = onBack, modifier = Modifier.width(Design.Size.hitMin)) {
                Icon(
                    Icons.AutoMirrored.Filled.ArrowBack,
                    contentDescription = stringResource(R.string.cd_back),
                    tint = chrome.icon,
                )
            }
            Text(
                text = title,
                style = Design.Font.title,
                color = chrome.text,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            actions()
        }
        HorizontalDivider(color = chrome.divider)
        content()
    }
}

@Composable
private fun EmptyHint(text: String) {
    val chrome = Design.chrome()
    Text(
        text = text,
        style = Design.Font.body,
        color = chrome.muted,
        modifier = Modifier
            .fillMaxWidth()
            .padding(Design.Space.xl),
    )
}

@Composable
fun BookmarksPage(model: BrowserModel) {
    val chrome = Design.chrome()
    var renameItem by remember { mutableStateOf<BookmarkItem?>(null) }
    var filter by remember { mutableStateOf(model.localQuery) }
    val visible = model.library.bookmarks.filter {
        it.title.contains(filter,true) || it.url.contains(filter,true) || it.folder.contains(filter,true)
    }
    val folders = visible.map { it.folder }.distinct().sorted()
    PageScaffold(
        title = stringResource(R.string.page_bookmarks),
        onBack = { model.closePage() },
        model = model,
        actions = {
            IconButton(onClick = { model.bookmarkActive() }) {
                Icon(Icons.Filled.Add, contentDescription = stringResource(R.string.bookmark_add), tint = chrome.icon)
            }
        },
    ) {
        Box(Modifier.padding(Design.Space.md).background(chrome.toolbar)) {
            Field(uiText("Search bookmarks"),filter) { filter = it }
        }
        if (visible.isEmpty()) {
            EmptyHint(if (filter.isBlank()) stringResource(R.string.bookmarks_empty) else uiText("No matching bookmarks"))
            return@PageScaffold
        }
        LazyColumn(Modifier.fillMaxSize()) {
            for (folder in listOf("") + folders.filter { it.isNotEmpty() }) {
                val itemsIn = visible.filter { it.folder == folder }
                if (itemsIn.isEmpty()) continue
                item(key = "f-$folder") {
                    if (folder.isNotEmpty()) {
                        Text(
                            folder,
                            style = Design.Font.label,
                            color = chrome.muted,
                            modifier = Modifier
                                .fillMaxWidth()
                                .background(chrome.strip)
                                .padding(Design.Space.md),
                        )
                    }
                }
                items(itemsIn, key = { it.id }) { b ->
                    var menu by remember { mutableStateOf(false) }
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .clickable { model.openUrl(b.url) }
                            .padding(Design.Space.md),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Icon(Icons.Filled.Bookmark, contentDescription = null, tint = Design.Brand.gold)
                        Spacer(Modifier.width(Design.Space.md))
                        Column(Modifier.weight(1f)) {
                            Text(b.title, style = Design.Font.body, color = chrome.text, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            Text(b.url, style = Design.Font.caption, color = chrome.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        }
                        IconButton(onClick = { menu = true }) {
                            Icon(Icons.Filled.Settings, contentDescription = stringResource(R.string.cd_menu), tint = chrome.icon)
                        }
                        DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.bookmark_rename), style = Design.Font.body, color = chrome.text) },
                                onClick = { menu = false; renameItem = b },
                            )
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.bookmark_delete), style = Design.Font.body, color = chrome.text) },
                                onClick = { menu = false; model.library.removeBookmark(b.id) },
                            )
                        }
                    }
                    HorizontalDivider(color = chrome.separator)
                }
            }
        }
    }
    renameItem?.let { b ->
        var name by remember { mutableStateOf(b.title) }
        AlertDialog(
            onDismissRequest = { renameItem = null },
            title = { Text(stringResource(R.string.bookmark_rename), style = Design.Font.subtitle, color = chrome.text) },
            text = {
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it },
                    singleLine = true,
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedBorderColor = chrome.accent,
                        unfocusedBorderColor = chrome.separator,
                        focusedTextColor = chrome.text,
                        unfocusedTextColor = chrome.text,
                    ),
                )
            },
            confirmButton = {
                TextButton(onClick = {
                    model.library.renameBookmark(b.id, name)
                    renameItem = null
                }) { Text(stringResource(R.string.done), style = Design.Font.label, color = chrome.accent) }
            },
            dismissButton = {
                TextButton(onClick = { renameItem = null }) {
                    Text(stringResource(R.string.cancel), style = Design.Font.label, color = chrome.muted)
                }
            },
            containerColor = chrome.toolbar,
        )
    }
}

@Composable
fun HistoryPage(model: BrowserModel) {
    val chrome = Design.chrome()
    var filter by remember { mutableStateOf(model.localQuery) }
    var confirmClear by remember { mutableStateOf(false) }
    if (confirmClear) AlertDialog(
        onDismissRequest = { confirmClear = false },
        title = { Text(uiText("Clear browsing history?")) },
        text = {
            val navigation = if (model.settings.restoreGribble && model.settings.restoreGribbleHistory)
                uiText(" Saved Back and Forward addresses will also be cleared. Open Gribble tabs won’t save their history again.") else ""
            Text(uiText("This also clears the list of recently closed tabs.%1 Cookies and bookmarks stay on this device.", navigation))
        },
        confirmButton = { TextButton(onClick = { model.clearHistory(); confirmClear = false }) { Text(uiText("Clear history")) } },
        dismissButton = { TextButton(onClick = { confirmClear = false }) { Text(uiText("Cancel")) } },
    )
    val rows = model.library.history.filter {
        filter.isBlank() || it.title.contains(filter, true) || it.url.contains(filter, true)
    }
    PageScaffold(
        title = stringResource(R.string.page_history),
        onBack = { model.closePage() },
        model = model,
        actions = {
            IconButton(onClick = { confirmClear = true }) {
                Icon(Icons.Filled.Delete, contentDescription = stringResource(R.string.history_clear), tint = chrome.icon)
            }
        },
    ) {
        OutlinedTextField(
            value = filter,
            onValueChange = { filter = it },
            singleLine = true,
            placeholder = { Text(stringResource(R.string.find_hint), style = Design.Font.body, color = chrome.muted) },
            leadingIcon = { Icon(Icons.Filled.Search, contentDescription = null, tint = chrome.icon) },
            colors = OutlinedTextFieldDefaults.colors(
                focusedBorderColor = chrome.accent,
                unfocusedBorderColor = chrome.separator,
                focusedTextColor = chrome.text,
                unfocusedTextColor = chrome.text,
            ),
            modifier = Modifier
                .fillMaxWidth()
                .padding(Design.Space.md),
        )
        if (rows.isEmpty()) {
            EmptyHint(stringResource(R.string.history_empty))
            return@PageScaffold
        }
        LazyColumn(Modifier.fillMaxSize()) {
            items(rows, key = { it.id }) { h: HistoryItem ->
                var menu by remember { mutableStateOf(false) }
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clickable { model.openUrl(h.url) }
                        .padding(Design.Space.md),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(Icons.Filled.History, contentDescription = null, tint = chrome.muted)
                    Spacer(Modifier.width(Design.Space.md))
                    Column(Modifier.weight(1f)) {
                        Text(h.title, style = Design.Font.body, color = chrome.text, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        Text(h.url, style = Design.Font.caption, color = chrome.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    IconButton(onClick = { menu = true }) {
                        Icon(Icons.Filled.Settings, contentDescription = stringResource(R.string.cd_menu), tint = chrome.icon)
                    }
                    DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.history_remove), style = Design.Font.body, color = chrome.text) },
                            onClick = { menu = false; model.removeHistory(h.url) },
                        )
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.history_forget_site), style = Design.Font.body, color = chrome.text) },
                            onClick = { menu = false; model.removeHistory(h.url,wholeSite = true) },
                        )
                    }
                }
                HorizontalDivider(color = chrome.separator)
            }
        }
    }
}

@Composable
fun UserScriptsPage(model: BrowserModel) {
    val chrome = Design.chrome()
    var text by remember { mutableStateOf(model.settings.userScriptsText) }
    var css by remember { mutableStateOf(model.settings.userStyleText) }
    var applyCss by remember { mutableStateOf(model.settings.autoStyle) }
    var issue by remember { mutableStateOf("") }
    fun save() {
        model.setUserScriptsText(text)
        model.setUserStyle(css, applyCss)
    }
    PageScaffold(
        title = stringResource(R.string.user_scripts_title),
        onBack = { model.closePage() },
        model = model,
    ) {
        Column(Modifier.verticalScroll(rememberScrollState()).padding(Design.Space.lg)) {
            Text(
                stringResource(R.string.user_scripts_hint),
                style = Design.Font.caption,
                color = chrome.muted,
            )
            Spacer(Modifier.height(Design.Space.md))
            OutlinedTextField(
                value = text,
                onValueChange = { text = it },
                modifier = Modifier
                    .fillMaxWidth()
                    .height(280.dp),
                label = { Text(stringResource(R.string.user_scripts_title), style = Design.Font.caption, color = chrome.muted) },
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = chrome.accent,
                    unfocusedBorderColor = chrome.separator,
                    focusedTextColor = chrome.text,
                    unfocusedTextColor = chrome.text,
                ),
            )
            Spacer(Modifier.height(Design.Space.md))
            Toggle(uiText("Apply my CSS automatically"), applyCss,
                uiText("Only use CSS you trust. It applies to every HTTPS page, including signed-in sites.")) { applyCss = it }
            OutlinedTextField(value = css, onValueChange = { css = it },
                modifier = Modifier.fillMaxWidth().height(160.dp),
                label = { Text("CSS", style = Design.Font.caption, color = chrome.muted) },
                colors = OutlinedTextFieldDefaults.colors(focusedBorderColor = chrome.accent,
                    unfocusedBorderColor = chrome.separator, focusedTextColor = chrome.text, unfocusedTextColor = chrome.text))
            if (!model.settings.javaScriptEnabled) Note(uiText("Enable JavaScript to run scripts and styles."))
            else if (issue.isNotEmpty()) Note(issue)
            Row(horizontalArrangement = Arrangement.spacedBy(Design.Space.md)) {
                TextButton(enabled = model.settings.javaScriptEnabled && text.isNotBlank(), onClick = {
                    save()
                    issue = if (model.injectUserScripts()) "" else uiText("Open a loaded HTTPS page in a WebView tab first.")
                }) {
                    Text(stringResource(R.string.user_scripts_run), style = Design.Font.label, color = chrome.accent)
                }
                TextButton(onClick = { save(); model.closePage() }) {
                    Text(stringResource(R.string.done), style = Design.Font.label, color = chrome.text)
                }
            }
        }
    }
}

@Composable
fun TranslatePage(model: BrowserModel) {
    val chrome = Design.chrome()
    val langs = org.gribble.browser.translationTargets
    PageScaffold(
        title = stringResource(R.string.menu_translate),
        onBack = { model.closePage() },
        model = model,
    ) {
        Column(Modifier.verticalScroll(rememberScrollState()).padding(Design.Space.lg)) {
            Text(
                stringResource(R.string.translate_hint),
                style = Design.Font.body,
                color = chrome.muted,
            )
            Spacer(Modifier.height(Design.Space.md))
            for ((lang,name) in langs) {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clickable {
                            model.updateTranslateLang(lang)
                            model.translateActive(lang)
                            model.closePage()
                        }
                        .padding(Design.Space.md),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(
                        name,
                        style = Design.Font.body,
                        color = if (model.translateLang == lang) chrome.accent else chrome.text,
                        modifier = Modifier.weight(1f),
                    )
                    if (model.translateLang == lang) {
                        Icon(Icons.Filled.Star, contentDescription = null, tint = chrome.accent)
                    }
                }
                HorizontalDivider(color = chrome.separator)
            }
        }
    }
}

@Composable
fun DevToolsPage(model: BrowserModel) {
    val chrome = Design.chrome()
    var script by remember { mutableStateOf("document.title") }
    var result by remember { mutableStateOf("") }
    var dom by remember { mutableStateOf("") }
    PageScaffold(
        title = stringResource(R.string.devtools_title),
        onBack = { model.closePage() },
        model = model,
        actions = {
            IconButton(onClick = { model.refreshConsole() }) {
                Icon(Icons.Filled.Refresh, contentDescription = stringResource(R.string.devtools_refresh), tint = chrome.icon)
            }
            IconButton(onClick = { model.clearConsole() }) {
                Icon(Icons.Filled.Delete, contentDescription = stringResource(R.string.history_clear), tint = chrome.icon)
            }
        },
    ) {
        LaunchedEffect(Unit) { model.refreshConsole() }
        Column(Modifier.verticalScroll(rememberScrollState()).padding(Design.Space.md)) {
            Text(stringResource(R.string.devtools_console), style = Design.Font.label, color = chrome.muted)
            Spacer(Modifier.height(Design.Space.sm))
            LazyColumn(
                Modifier
                    .fillMaxWidth()
                    .height(180.dp)
                    .background(chrome.field)
                    .padding(Design.Space.sm),
            ) {
                items(model.consoleLogs) { line ->
                    Text(line, style = Design.Font.caption, color = chrome.text, maxLines = 2)
                }
            }
            Spacer(Modifier.height(Design.Space.md))
            OutlinedTextField(
                value = script,
                onValueChange = { script = it },
                singleLine = true,
                label = { Text(stringResource(R.string.devtools_eval), style = Design.Font.caption, color = chrome.muted) },
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = chrome.accent,
                    unfocusedBorderColor = chrome.separator,
                    focusedTextColor = chrome.text,
                    unfocusedTextColor = chrome.text,
                ),
                modifier = Modifier.fillMaxWidth(),
            )
            Row(horizontalArrangement = Arrangement.spacedBy(Design.Space.sm)) {
                TextButton(onClick = {
                    model.devToolsEval(script) { result = it }
                }) {
                    Text(stringResource(R.string.devtools_run), style = Design.Font.label, color = chrome.accent)
                }
                TextButton(onClick = {
                    model.domSnapshot { dom = it.take(4000) }
                }) {
                    Text(stringResource(R.string.devtools_dom), style = Design.Font.label, color = chrome.text)
                }
            }
            Text(result, style = Design.Font.caption, color = chrome.muted)
            if (dom.isNotEmpty()) {
                Text(dom, style = Design.Font.caption, color = chrome.text, maxLines = 12)
            }
        }
    }
}

@Composable
fun HelpPage(model: BrowserModel) {
    val chrome = Design.chrome()
    PageScaffold(
        title = stringResource(R.string.help_title),
        onBack = { model.closePage() },
        model = model,
    ) {
        Text(
            text = stringResource(R.string.help_body),
            style = Design.Font.body,
            color = chrome.text,
            modifier = Modifier.padding(Design.Space.lg),
        )
    }
}
