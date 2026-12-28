package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import android.content.Intent
import org.gribble.browser.BuildConfig
import androidx.compose.material.icons.filled.AutoAwesome
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material.icons.filled.DarkMode
import androidx.compose.material.icons.filled.Language
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import org.gribble.browser.data.imageProvider
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.HistoryToggleOff
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.ArrowForward
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.ContentPaste
import androidx.compose.material.icons.filled.DesktopWindows
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.FileOpen
import androidx.compose.material.icons.filled.History
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material.icons.filled.Block
import androidx.compose.material.icons.filled.Shield
import androidx.compose.material.icons.filled.Tab
import androidx.compose.material.icons.filled.ExpandMore
import androidx.compose.material.icons.filled.ExpandLess
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material.icons.automirrored.filled.Redo
import androidx.compose.foundation.layout.heightIn
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import org.gribble.browser.data.exemptSites
import org.gribble.browser.engine.ElementMode
import org.gribble.browser.engine.elementHost
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Feedback
import androidx.compose.material.icons.filled.SelectAll
import androidx.compose.material.icons.filled.Settings
import org.gribble.browser.engine.openVideoTools
import androidx.compose.material.icons.filled.Movie
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.filled.Star
import androidx.compose.material.icons.filled.ZoomIn
import androidx.compose.material.icons.filled.ZoomOut
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

@Composable
fun OverflowMenu(model: BrowserModel, phoneToolbarActions: Boolean = false) {
    val chrome = Design.chrome()
    val context = LocalContext.current
    val shareChooserLabel = stringResource(R.string.menu_share)
    val openFileLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        runCatching {
            context.contentResolver.openInputStream(uri)?.use { input ->
                val bytes = input.readNBytes(2_097_153)
                require(bytes.size <= 2_097_152)
                val html = bytes.toString(Charsets.UTF_8)
                val name = uri.lastPathSegment?.substringAfterLast('/') ?: "local.html"
                model.openFileHtml(html, name)
            }
        }.onFailure { android.widget.Toast.makeText(context, uiText("Choose an HTML file under 2 MB"), android.widget.Toast.LENGTH_LONG).show() }
        model.showMenu = false
    }

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(chrome.sheet)
            .verticalScroll(rememberScrollState())
            .padding(bottom = Design.Space.xl),
    ) {
        val page = model.activeTab
        val pageUrl = page?.url.orEmpty()
        val cleanUrl = org.gribble.browser.data.withoutTracking(pageUrl)
        val pageZoom = page?.native == true
        val resetSize = if (pageZoom) uiText("Reset zoom") else uiText("Reset text")
        val canZoom = org.gribble.browser.data.appearanceHost(pageUrl) != null
        val host = page?.let { elementHost(it.url, it.isPrivate) }
        val native = page?.let { model.engine.nativeTabs[it.id] }
        val canPick = host != null && page?.isLoading == false &&
            if (pageZoom) native?.ready == true && !native.applyingFilters else model.settings.javaScriptEnabled
        val canSave = canPick && model.contentBlocking && model.settings.cosmeticFilters &&
            model.settings.useMyFilters && host != null && host !in model.settings.exemptSites()
        fun pick(mode: ElementMode) {
            model.showMenu = false
            if (model.isFinding) model.endFind()
            model.pickingImage = false
            model.picking = mode
        }

        MenuGridRow {
            GridAction(Icons.Filled.Star, stringResource(R.string.menu_bookmarks), chrome.accent) {
                model.open(ChromePage.Bookmarks)
            }
            GridAction(Icons.Filled.History, stringResource(R.string.menu_history), chrome.accent) {
                model.open(ChromePage.History)
            }
            GridAction(Icons.Filled.Download, uiText("Downloads"), chrome.accent) {
                model.open(ChromePage.Downloads)
            }
            GridAction(Icons.Filled.Settings, stringResource(R.string.menu_settings), chrome.accent) {
                model.showSettings()
            }
        }
        MenuGridRow {
            GridAction(Icons.Filled.VisibilityOff, uiText("Hide element"), chrome.accent, enabled = canPick) {
                pick(ElementMode.Zap)
            }
            GridAction(Icons.Filled.Block, uiText("Block element"), enabled = canSave) {
                pick(ElementMode.Block)
            }
        }
        MenuGridRow {
            GridAction(Icons.Filled.DarkMode, uiText("Dark Reader"), chrome.accent) { model.showDarkSettings() }
            GridAction(Icons.Filled.Shield, uiText("Filter settings")) { model.showBlockingSettings() }
        }
        MenuSection(uiText("Page"), expandedInitially = true) {
            MenuGridRow {
                GridAction(Icons.Filled.Search, stringResource(R.string.menu_find), enabled = model.pageFind.available) {
                    model.beginFind()
                    model.showMenu = false
                }
                if (model.isLoading) GridAction(Icons.Filled.Close, stringResource(R.string.menu_stop)) {
                    model.stop()
                    model.showMenu = false
                } else GridAction(Icons.Filled.Refresh, stringResource(R.string.menu_reload)) {
                    model.reload()
                    model.showMenu = false
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.Star, stringResource(R.string.menu_bookmark_page)) {
                    model.bookmarkActive()
                    model.showMenu = false
                }
                GridAction(Icons.Filled.Share, shareChooserLabel) {
                    val text = model.shareText()
                    val send = Intent(Intent.ACTION_SEND).apply {
                        type = "text/plain"
                        putExtra(Intent.EXTRA_TEXT, text)
                    }
                    context.startActivity(Intent.createChooser(send, shareChooserLabel))
                    model.showMenu = false
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.DesktopWindows, if (model.isDesktopMode) uiText("Request mobile site") else stringResource(R.string.menu_desktop_site), enabled = model.activeTab?.native != true) {
                    model.updateDesktopMode(!model.isDesktopMode)
                    model.showMenu = false
                }
                GridAction(Icons.Filled.Search, stringResource(R.string.menu_translate)) {
                    model.openTranslate()
                }
            }
            if (pageUrl.startsWith("https://")) {
                MenuGridRow {
                    GridAction(Icons.Filled.ContentCopy, uiText("Copy URL")) {
                        context.getSystemService(android.content.ClipboardManager::class.java)
                            .setPrimaryClip(android.content.ClipData.newPlainText("URL", pageUrl))
                        model.showMenu = false
                    }
                    if (cleanUrl != pageUrl) GridAction(Icons.Filled.ContentCopy, uiText("Copy without tracking")) {
                        context.getSystemService(android.content.ClipboardManager::class.java)
                            .setPrimaryClip(android.content.ClipData.newPlainText("URL", cleanUrl))
                        model.showMenu = false
                    }
                }
            }
        }
        MenuSection(uiText("Tabs")) {
            MenuGridRow {
                GridAction(Icons.Filled.Add, stringResource(R.string.menu_new_tab)) {
                    model.showMenu = false
                    model.newTab()
                }
                GridAction(Icons.Filled.HistoryToggleOff, stringResource(R.string.menu_new_private_tab)) {
                    model.newPrivateTab()
                    model.showMenu = false
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.Tab, uiText("Tabs")) {
                    model.showMenu = false
                    model.tabControls.capture()
                    model.showTabsSheet = true
                }
                GridAction(Icons.Filled.Add, uiText("Stack tab")) {
                    if (model.activeTab != null) model.moveTabToNewStack(model.activeTabId)
                    model.showMenu = false
                    model.tabControls.capture()
                    model.showTabsSheet = true
                }
            }
            MenuGridRow {
                GridAction(Icons.AutoMirrored.Filled.ArrowBack, stringResource(R.string.menu_prev_tab)) {
                    model.openPreviousTab()
                    model.showMenu = false
                }
                GridAction(Icons.AutoMirrored.Filled.ArrowForward, stringResource(R.string.menu_next_tab)) {
                    model.openNextTab()
                    model.showMenu = false
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.ContentCopy, stringResource(R.string.menu_duplicate_tab), enabled = model.activeTab?.let { !it.native || it.url.startsWith("https://") } == true) {
                    model.duplicateActiveTab()
                    model.showMenu = false
                }
                GridAction(Icons.Filled.DesktopWindows, if (model.splitTabId == 0) uiText("Tile tabs") else uiText("Close tiles")) {
                    if (model.splitTabId == 0 && (model.activeTab?.url.isNullOrEmpty() ||
                        model.tabs.none { it.id != model.activeTabId && it.url.isNotBlank() })) {
                        android.widget.Toast.makeText(context, uiText("Open two pages to tile tabs"), android.widget.Toast.LENGTH_SHORT).show()
                    } else model.toggleSplit()
                    model.showMenu = false
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.History, stringResource(R.string.menu_reopen_tab)) {
                    model.reopenClosedTab()
                    model.showMenu = false
                }
                GridAction(Icons.Filled.Close, stringResource(R.string.menu_close_tab)) {
                    model.closeActiveTab()
                    model.showMenu = false
                }
            }
        }
        MenuSection(uiText("Appearance")) {
            MenuGridRow {
                GridAction(Icons.Filled.AutoAwesome, uiText("Patterns"), chrome.accent) { model.showBackgroundSettings() }
                GridAction(Icons.Filled.Movie, uiText("Video tools"), enabled = model.activeTab?.native == false && model.settings.javaScriptEnabled) {
                    model.showMenu = false
                    model.openVideoTools(context)
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.ZoomOut, if (pageZoom) uiText("Zoom out") else stringResource(R.string.menu_zoom_out),enabled=canZoom && model.pageTextSize>50) {
                    model.zoomOut()
                    model.showMenu = false
                }
                GridAction(Icons.Filled.ZoomOut, if (canZoom) "$resetSize · ${model.pageTextSize}%" else resetSize, enabled = canZoom) {
                    model.resetZoom()
                    model.showMenu = false
                }
                GridAction(Icons.Filled.ZoomIn, if (pageZoom) uiText("Zoom in") else stringResource(R.string.menu_zoom_in),enabled=canZoom && model.pageTextSize<300) {
                    model.zoomIn()
                    model.showMenu = false
                }
            }
        }
        MenuSection(uiText("Tools")) {
            MenuGridRow {
                GridAction(Icons.Filled.Home, uiText("Home")) {
                    model.goHome()
                    model.showMenu = false
                }
                GridAction(Icons.Filled.FileOpen, stringResource(R.string.menu_open_file)) {
                    openFileLauncher.launch(arrayOf("text/html"))
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.FileOpen, stringResource(R.string.menu_user_scripts)) {
                    model.open(ChromePage.UserScripts)
                }
                GridAction(Icons.Filled.Shield, if (model.contentBlocking) uiText("Blocking on · all sites") else uiText("Blocking off · all sites")) {
                    model.updateContentBlocking(!model.contentBlocking)
                    model.showMenu = false
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.History, stringResource(R.string.menu_task_manager)) {
                    model.open(ChromePage.TaskManager)
                }
                GridAction(Icons.Filled.Settings, stringResource(R.string.menu_devtools), enabled = model.activeTab?.native != true) {
                    model.open(ChromePage.DevTools)
                }
            }
            if (model.settings.imageProvider() != null || model.settings.debugMenu) {
                MenuGridRow {
                    if (model.settings.imageProvider() != null) {
                        GridAction(Icons.Filled.Search,uiText("Search image"),enabled=canZoom && model.settings.javaScriptEnabled) {
                            model.showMenu=false
                            model.pickingImage=true
                        }
                    }
                    if (model.settings.debugMenu) {
                        GridAction(Icons.Filled.Refresh, if (model.settings.tabMonitor) uiText("Hide monitor") else uiText("Show monitor")) {
                            model.settings.tabMonitor = !model.settings.tabMonitor
                            model.showMenu = false
                        }
                    }
                }
            }
            MenuGridRow {
                if (BuildConfig.HAS_RENDERER) {
                    GridAction(Icons.Filled.Tune, uiText("Quick settings"), chrome.accent) { model.open(ChromePage.Settings) }
                    if (model.gribbleDefault) {
                        GridAction(Icons.Filled.Language, uiText("New WebView tab"), chrome.accent) {
                            model.newTab("",gribble=false,focusNewTab=true)
                        }
                    } else GridAction(Icons.Filled.Language, uiText("New Gribble tab"), chrome.accent) {
                        model.openNativeTab(focusNewTab=true)
                    }
                }
            }
            model.comparablePage?.let { page ->
                val noHistory = page.isPrivate || model.privateSession
                val cookies = when {
                    !page.native -> uiText("Fresh Gribble cookies")
                    noHistory && model.engine.isolatedSessions -> uiText("No-history WebView cookies")
                    else -> uiText("Shared WebView cookies")
                }
                Row(Modifier.fillMaxWidth().clickable { model.openInOtherEngine(page) }
                    .padding(horizontal = Design.Space.xl, vertical = Design.Space.sm),
                    verticalAlignment = Alignment.CenterVertically) {
                    Icon(Icons.Filled.Language, null, tint = chrome.accent)
                    Column(Modifier.padding(start = Design.Space.md)) {
                        Text(if (page.native) uiText("Open page in WebView") else uiText("Open page in Gribble"),
                            style = Design.Font.body, color = chrome.text)
                        Text((if (noHistory) uiText("New no-history tab") else uiText("New tab")) + " · " + cookies,
                            style = Design.Font.caption, color = chrome.muted)
                    }
                }
            }
        }
        if (!pageZoom) {
            MenuSection(uiText("Edit")) {
                MenuGridRow {
                    GridAction(Icons.Filled.SelectAll, stringResource(R.string.menu_select_all), enabled = model.activeTab?.native != true) {
                        model.selectAllInPage()
                        model.showMenu = false
                    }
                    GridAction(Icons.Filled.ContentPaste, stringResource(R.string.menu_copy_page), enabled = model.activeTab?.native != true) {
                        model.copyPage()
                        model.showMenu = false
                    }
                }
                MenuGridRow {
                    GridAction(Icons.Filled.ContentPaste, stringResource(R.string.menu_paste), enabled = model.activeTab?.native != true) {
                        val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as android.content.ClipboardManager
                        val text = cm.primaryClip?.getItemAt(0)?.coerceToText(context)?.toString().orEmpty()
                        model.pasteFromClipboard(text)
                        model.showMenu = false
                    }
                    GridAction(Icons.Filled.ContentPaste, stringResource(R.string.menu_paste_match_style), enabled = model.activeTab?.native != true) {
                        val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as android.content.ClipboardManager
                        val item = cm.primaryClip?.getItemAt(0)
                        val plain = item?.coerceToText(context)?.toString().orEmpty()
                        val html = item?.htmlText ?: plain
                        model.pasteAndMatchStyle(html, plain)
                        model.showMenu = false
                    }
                }
                MenuGridRow {
                    GridAction(Icons.AutoMirrored.Filled.Undo, stringResource(R.string.menu_undo), enabled = model.activeTab?.native != true) {
                        model.undo()
                        model.showMenu = false
                    }
                    GridAction(Icons.AutoMirrored.Filled.Redo, stringResource(R.string.menu_redo), enabled = model.activeTab?.native != true) {
                        model.redo()
                        model.showMenu = false
                    }
                }
            }
        }
        MenuSection(uiText("Browser")) {
            if (phoneToolbarActions && ((model.settings.toolbarSearch && model.settings.searchAsButton) || model.settings.showFeedback)) {
                MenuGridRow {
                    if (model.settings.toolbarSearch && model.settings.searchAsButton) {
                        GridAction(Icons.Filled.Search, if (model.searchExpanded) uiText("Hide search field") else uiText("Show search field")) {
                            model.searchExpanded = !model.searchExpanded
                            model.showMenu = false
                        }
                    }
                    if (model.settings.showFeedback) {
                        GridAction(Icons.Filled.Feedback, uiText("Feedback")) {
                            model.showMenu = false
                            model.showFeedbackSettings()
                        }
                    }
                }
            }
            MenuGridRow {
                GridAction(Icons.Filled.Settings, stringResource(R.string.menu_help)) {
                    model.open(ChromePage.Help)
                }
                GridAction(Icons.Filled.Close, stringResource(R.string.menu_quit)) {
                    model.showMenu = false
                    model.quitApp()
                }
            }
        }
    }
}

@Composable
private fun MenuSection(title: String, expandedInitially: Boolean = false, content: @Composable () -> Unit) {
    val chrome = Design.chrome()
    var expanded by rememberSaveable { mutableStateOf(expandedInitially) }
    HorizontalDivider(color = chrome.divider)
    Row(Modifier.fillMaxWidth().clickable { expanded = !expanded }
        .heightIn(min = 48.dp).padding(horizontal = Design.Space.xl),
        verticalAlignment = Alignment.CenterVertically) {
        Text(title, Modifier.weight(1f), style = Design.Font.body, color = chrome.text)
        Icon(if (expanded) Icons.Filled.ExpandLess else Icons.Filled.ExpandMore,
            if (expanded) uiText("Collapse") else uiText("Expand"), tint = chrome.muted)
    }
    if (expanded) content()
}

@Composable
private fun MenuGridRow(content: @Composable androidx.compose.foundation.layout.RowScope.() -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = Design.Space.md, vertical = 2.dp),
        horizontalArrangement = Arrangement.spacedBy(4.dp),
        content = content,
    )
}

@Composable
private fun androidx.compose.foundation.layout.RowScope.GridAction(
    icon: ImageVector,
    label: String,
    tint: androidx.compose.ui.graphics.Color? = null,
    enabled: Boolean = true,
    onClick: () -> Unit,
) {
    val resolvedTint = if (enabled) tint ?: Design.chrome().icon else Design.chrome().muted
    val chrome = Design.chrome()
    Column(
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
        modifier = Modifier.weight(1f)
            .clip(RoundedCornerShape(Design.corner(12.dp)))
            .background(chrome.field)
            .clickable(enabled = enabled, onClick = onClick)
            .heightIn(min = 64.dp)
            .padding(horizontal = 3.dp, vertical = 6.dp),
    ) {
        Icon(icon, contentDescription = null, tint = resolvedTint, modifier = Modifier.size(22.dp))
        Spacer(Modifier.height(4.dp))
        Text(label, style = Design.Font.tile, color = if (enabled) chrome.text else chrome.muted,
            textAlign = TextAlign.Center, maxLines = 3, overflow = TextOverflow.Ellipsis)
    }
}
