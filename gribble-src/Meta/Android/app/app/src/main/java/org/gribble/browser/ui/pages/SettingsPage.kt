package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import android.app.Activity
import android.content.Intent
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import org.gribble.browser.BuildConfig
import org.gribble.browser.DesktopSettingsActivity
import org.gribble.browser.desktopSite
import org.gribble.browser.desktopDraftFile
import org.gribble.browser.permissionDraftFile
import org.gribble.browser.data.prepareDesktopChanges
import org.gribble.browser.data.customSearchBackup
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.shared.OpenClankBrandBand

internal enum class Panel(val title: String, val detail: String, val icon: ImageVector, val terms: String) {
    Overview("Overview","All settings",Icons.Default.GridView,""),
    Appearance("Appearance","Theme, fonts and page colors",Icons.Default.Palette,"theme interface system light dark reader backgrounds emoji drift pattern zoom size font toolbar home motion scrollbars"),
    Search("Search","Engines and shortcuts",Icons.Default.Search,"default engine private custom search URL template dashboard"),
    Tabs("Tabs and startup","Renderer, stacks and sessions",Icons.Default.Tab,"renderer gribble webview engine home restore session new tab bookmarks notes clock tile split stack open page start"),
    Downloads("Downloads","Folders, queue and torrents",Icons.Default.Download,"save files downloads folder location queue limits retry DownThemAll torrent magnet peer seeding upload"),
    Memory("Memory","Background tabs and memory",Icons.Default.Memory,"pause sleep suspend hidden cache discard hibernate hibernation timeout"),
    Mouse("Touch","Long press and radial menu",Icons.Default.TouchApp,"mouse web context radial hold long press touch labels size reverse selection commands order"),
    Privacy("Privacy and security","Browsing data and cookies",Icons.Default.Shield,"skip history cookies third party clear site storage cache private reopen"),
    Permissions("Permissions","Site access, media and scripts",Icons.Default.Key,"camera microphone location javascript images autoplay site storage desktop sites github youtube comic clankify user script"),
    Blocking("Content blocking","Filters and exceptions",Icons.Default.Block,"network blocker ads trackers social facebook twitter linkedin widgets remote fonts rules exceptions"),
    Languages("Languages","Website languages and translation",Icons.Default.Language,"language translate target"),
    Feedback("Feedback","Browser diagnostics",Icons.Default.Feedback,"report issue version diagnostic copy bug"),
    Advanced("Advanced","DNS, cache and developer tools",Icons.Default.Tune,"remote debugging console devtools about version developer webview"),
    Dark("Dark Reader","Website appearance and site rules",Icons.Default.DarkMode,"dark reader force dark theme automatic brightness contrast sepia grayscale custom stylesheet css controls font stroke palettes presets profiles scheduling sunset exceptions export import reset engine dynamic static svg"),
    Background("Browser background","Patterns, motion and colors",Icons.Default.AutoAwesome,"emoji drift kitchen signal weave dots gem rain matrix blueprint lcars kene route field synapse constellation perlin flow petals sparkles embers advanced speed intensity ink size motion")
}

@Composable
fun SettingsPage(model: BrowserModel) {
    val c = Design.chrome()
    val top = Panel.entries.takeWhile { it != Panel.Dark }
    val path = rememberSaveable(saver=SettingsPath.saver) {
        SettingsPath(when {
            model.openDownloadSettings -> SettingsEntry(Panel.Downloads)
            model.openDashboardSettings -> SettingsEntry(Panel.Appearance,"Dashboard widgets")
            model.openBackgroundSettings -> SettingsEntry(Panel.Background)
            model.openDarkSettings -> SettingsEntry(Panel.Dark)
            model.openFeedbackSettings -> SettingsEntry(Panel.Feedback)
            model.openBlockingSettings -> SettingsEntry(Panel.Blocking)
            else -> SettingsEntry(Panel.Overview)
        })
    }
    val entry = path.current
    val panel = entry.panel
    val query = entry.query
    val context = LocalContext.current
    val currentSite = model.activeTab?.url?.startsWith("https://") == true
    val patterns = remember { org.json.JSONArray(org.gribble.browser.engine.SceneAssets.read(context,"patterns.json")).objects() }
    val scope = rememberCoroutineScope()
    var preview by rememberSaveable { mutableStateOf<String?>(null) }
    var ruleAction by rememberSaveable { mutableStateOf<String?>(null) }
    var darkAction by rememberSaveable { mutableStateOf<String?>(null) }
    var savingDesktop by remember { mutableStateOf(false) }
    var direct by rememberSaveable { mutableStateOf(false) }
    var review by remember { mutableStateOf<DataRemoval?>(null) }
    review?.let { RemovalReview(model, it) { review = null } }
    val exportSearch = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) scope.launch {
            val message = try {
                val bytes = model.settings.customSearchBackup()
                withContext(Dispatchers.IO) {
                    requireNotNull(context.contentResolver.openOutputStream(uri,"wt")).use { it.write(bytes) }
                }
                uiText("Custom search engines exported.")
            } catch (cancelled: kotlinx.coroutines.CancellationException) {
                throw cancelled
            } catch (_: Exception) {
                uiText("Could not export custom search engines.")
            }
            Toast.makeText(context,message,Toast.LENGTH_LONG).show()
        }
    }
    fun saveEngines() {
        try {
            exportSearch.launch("custom-search-engines.json")
        } catch (_: android.content.ActivityNotFoundException) {
            Toast.makeText(context,uiText("No document picker is available."),Toast.LENGTH_LONG).show()
        }
    }
    val editor = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val returnToTab = direct
        direct = false
        if (result.resultCode == Activity.RESULT_FIRST_USER) {
            Toast.makeText(context,uiText("Full settings unavailable. Opened quick settings."),Toast.LENGTH_LONG).show()
        } else if (result.resultCode == Activity.RESULT_CANCELED && returnToTab) {
            model.closePage()
        } else if (result.resultCode == Activity.RESULT_OK) {
            savingDesktop = true
            scope.launch {
                val previous = model.settings.background
                val keys = patterns.map { it.getString("key") }.toSet()
                try {
                    val applyControls = org.gribble.browser.PhoneControls.prepare(
                        result.data?.getStringExtra("phoneControls") ?: "{}")
                    val changes = withContext(Dispatchers.IO) {
                        val file = context.desktopDraftFile()
                        val permissions = context.permissionDraftFile()
                        try {
                            require(file.length() in 1..16_777_216L)
                            require(permissions.length() in 1..16_777_216L)
                            model.settings.prepareDesktopChanges(org.json.JSONObject(file.readText()),
                                org.json.JSONObject(permissions.readText()), keys, previous)
                        } finally {
                            file.delete()
                            permissions.delete()
                        }
                    }
                    val wasRestoring = model.settings.startup == "restore"
                    changes(model.settings)
                    result.data?.getStringExtra("phonePosition")?.takeIf { it in org.gribble.browser.data.phonePlacements }
                        ?.let { model.settings.phoneTabs = it }
                    result.data?.getStringExtra("phoneServices")?.takeIf { it.matches(Regex("[01]{3}")) }?.let {
                        model.settings.automaticConnections = it[0] == '1'
                        model.settings.autoFilters = it[1] == '1'
                        model.settings.allowDataChecks = it[2] == '1'
                    }
                    if (model.contentBlocking != model.settings.blockContent)
                        model.updateContentBlocking(model.settings.blockContent)
                    applyControls(model)
                    if (!wasRestoring && model.settings.startup == "restore") model.saveSession()
                    model.engine.refreshTextSizes()
                    if (!model.settings.multiSelect) model.tabControls.clearSelection()
                    if (!model.settings.keepSnapshots) model.tabControls.clearPreviews()
                    if (model.engine.audio.supported) model.engine.audio.refresh()
                    model.engine.refreshAppearance()
                    when (val target = result.data?.getStringExtra("settingsDestination")) {
                        "favorites" -> path.open(Panel.Appearance,"Favorites")
                        "dashboard-files" -> path.open(Panel.Appearance,"Dashboard files")
                        "scene" -> {
                            path.open(Panel.Background)
                            preview = ""
                        }
                        "dark-css" -> {
                            val site = result.data?.getStringExtra("siteOrigin")
                            if (site != null && site == model.activeTab?.let { desktopSite(it.url,it.isPrivate) }) {
                                darkAction = target
                                path.open(Panel.Dark,"Current site")
                            } else Toast.makeText(context,uiText("The active site changed. Open its settings to export CSS."),Toast.LENGTH_LONG).show()
                        }
                        "dark-import", "dark-export", "dark-update", "dark-restore" -> {
                            val fileAction = target == "dark-import" || target == "dark-export"
                            darkAction = target
                            path.open(Panel.Dark, if (fileAction) "Backup and reset" else "Compatibility data")
                        }
                        "filter-lists" -> path.open(Panel.Blocking,"Filter lists")
                        "blocking-log" -> path.open(Panel.Blocking,"Blocking log")
                        "memory" -> path.open(Panel.Memory,"Background tabs")
                        "touch" -> path.open(Panel.Mouse)
                        "search-export" -> {
                            path.open(Panel.Search,"Manage search engines")
                            saveEngines()
                        }
                        "scripts" -> model.open(org.gribble.browser.model.ChromePage.UserScripts)
                        "feedback" -> path.open(Panel.Feedback)
                        "advanced" -> path.open(Panel.Advanced)
                        else -> RuleFile.entries.find { it.accepts(target) }?.let {
                            ruleAction = target
                            path.open(Panel.Blocking,it.section)
                        }
                    }
                    review = DataRemoval.fromEditor(result.data?.getStringExtra(DataRemoval.EXTRA))
                    if (returnToTab && review == null && result.data?.getStringExtra("settingsDestination") == null)
                        model.closePage()
                } catch (e: kotlinx.coroutines.CancellationException) {
                    throw e
                } catch (e: Exception) {
                    android.util.Log.e("DesktopSettings", "Could not apply settings", e)
                    Toast.makeText(context,uiText("Could not apply settings. Check search, startup, permissions and blocking rules."),Toast.LENGTH_LONG).show()
                } finally {
                    savingDesktop = false
                }
            }
        }
    }
    val links = remember(patterns,currentSite) { searchableSections(patterns,currentSite) }
    preview?.let { key ->
        BackgroundPreview(model,patterns,key) { preview=null }
        return
    }
    val tabs = rememberLazyListState()
    val active = if (panel in top) panel else Panel.Appearance
    LaunchedEffect(active) { tabs.animateScrollToItem((active.ordinal-1).coerceAtLeast(0)) }
    fun openDesktop(section: String) {
        if (savingDesktop) return
        val site = model.activeTab?.let { desktopSite(it.url,it.isPrivate) }
        try {
            editor.launch(Intent(context, DesktopSettingsActivity::class.java)
                .putExtra("tabEngine",model.activeTab?.engineName)
                .putExtra("siteOrigin",site).putExtra("section",section))
        } catch (error: android.content.ActivityNotFoundException) {
            direct = false
            Toast.makeText(context,uiText("Full settings unavailable. Opened quick settings."),Toast.LENGTH_LONG).show()
        }
    }
    LaunchedEffect(model) {
        model.takeSettingsSection()?.let { section ->
            direct = true
            openDesktop(section)
        }
    }
    fun choose(next: Panel, title: String = "") = path.open(next,title)
    var reviewDrafts by rememberSaveable { mutableStateOf(false) }
    val unsaved = model.darkDrafts.unsaved
    if (reviewDrafts && unsaved.isNotEmpty()) {
        AlertDialog(onDismissRequest={ reviewDrafts=false },
            title={ Text(uiText("Unsaved Dark Reader edits")) },
            text={
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    Text(uiText("Choose a draft to review before closing Settings."))
                    for (field in unsaved.sorted()) {
                        val label = when (field) {
                            "fontFamily" -> uiText("Font family")
                            "stylesheet" -> uiText("Custom stylesheet")
                            "enabledFor" -> uiText("Always enable")
                            "disabledFor" -> uiText("Always disable")
                            else -> fixCategories.getValue(field).label
                        }
                        TextButton(onClick={
                            reviewDrafts=false
                            if (field in fixCategories) model.darkDrafts.fixKey=field
                            choose(Panel.Dark,draftSection(field))
                        }) { Text(uiText("Review %1", label)) }
                    }
                }
            },
            dismissButton={ TextButton(onClick={ reviewDrafts=false }) { Text(uiText("Stay")) } },
            confirmButton={ TextButton(onClick={ reviewDrafts=false; model.closePage() }) { Text(uiText("Discard and close")) } })
    }
    val heading = if (query!=null || panel==Panel.Overview) uiText("Settings") else uiText(panel.title)
    PageScaffold(heading,onBack = {
        if (!path.back()) {
            if (unsaved.isEmpty()) model.closePage() else reviewDrafts=true
        }
    },model = model,actions = {
        if (query==null && panel!=Panel.Overview) {
            val jumps = buildList {
                if (panel==Panel.Appearance) {
                    add(SectionLink(Panel.Dark,Panel.Dark.title))
                    add(SectionLink(Panel.Background,Panel.Background.title))
                }
                addAll(links.filter { it.panel==panel })
                if (panel==Panel.Background) {
                    val key = org.json.JSONObject(model.settings.background).optString("pattern")
                    val pattern = patterns.find { it.getString("key")==key }
                    if (pattern!=null && pattern.getJSONArray("controls").length()>0)
                        add(SectionLink(panel,pattern.getString("title")+" controls"))
                }
            }
            val desktop = BuildConfig.HAS_RENDERER && panel != Panel.Mouse
            if (desktop || jumps.size > 1)
                SectionMenu(jumps,if (desktop) ({ openDesktop(panel.name.lowercase()) }) else null) { choose(it.panel,it.title) }
        }
        if (panel==Panel.Background && query==null) IconButton(onClick={preview=""}) {
            Icon(Icons.Default.Fullscreen,uiText("Preview backgrounds"),tint=c.icon)
        }
        IconButton(onClick = { if (query==null) path.search() else path.back() }) {
            Icon(if (query == null) Icons.Filled.Search else Icons.Filled.Close,uiText("Search settings"), tint = c.icon)
        }
    }) {
        if (model.settings.showBand) OpenClankBrandBand()
        if (query != null) {
            Box(Modifier.background(c.toolbar).padding(Design.spacing(12.dp))) {
                val focus = remember { FocusRequester() }
                OutlinedTextField(query, entry::type,Modifier.fillMaxWidth().focusRequester(focus),
                    label = { Text(uiText("Search settings")) },singleLine=true)
                LaunchedEffect(Unit) { focus.requestFocus() }
            }
        } else LazyRow(Modifier.fillMaxWidth().background(c.toolbar),state=tabs,contentPadding=PaddingValues(horizontal=8.dp)) {
            items(top) { category ->
                Column(Modifier.clickable { choose(category) }) {
                    Text(uiText(category.title),Modifier.padding(horizontal=12.dp,vertical=14.dp),
                        style=Design.Font.comic(15,FontWeight.SemiBold),color=if (active==category) c.text else c.muted)
                    if (category==active) Box(Modifier.padding(start=12.dp).size(36.dp,3.dp).background(Design.Brand.gold))
                }
            }
        }
        BoxWithConstraints(Modifier.fillMaxSize().imePadding(),contentAlignment=Alignment.TopCenter) {
            val columns = when {
                maxWidth >= 940.dp -> 4
                maxWidth >= 620.dp -> 3
                maxWidth >= 340.dp -> 2
                else -> 1
            }
            if (!query.isNullOrBlank()) {
                val matches = remember(links,query) { links.ranked(query) }
                androidx.compose.foundation.lazy.LazyColumn(Modifier.widthIn(max=720.dp).fillMaxWidth(),
                    state=entry.results,contentPadding=PaddingValues(14.dp),verticalArrangement=Arrangement.spacedBy(6.dp)) {
                    if (matches.isEmpty()) item { Text(uiText("No matching settings"),color=c.text) }
                    items(matches) { result ->
                        Row(Modifier.fillMaxWidth().clip(RoundedCornerShape(Design.Size.cornerMd)).background(c.toolbar)
                            .clickable { if (result.pattern != null) preview = result.pattern else choose(result.panel,result.title) }.padding(12.dp),verticalAlignment=Alignment.CenterVertically) {
                            Icon(result.panel.icon,null,tint=c.accent)
                            Column(Modifier.padding(start=14.dp).weight(1f)) {
                                Text(sectionTitle(result.title),style=Design.Font.body,color=c.text)
                                Note(if (result.pattern != null) uiText("Preview background") else if (result.panel in top) uiText(result.panel.title) else uiText("Appearance  ›  %1", uiText(result.panel.title)))
                            }
                            Text("›",style=Design.Font.title,color=c.accent)
                        }
                    }
                }
            } else if (query != null || panel == Panel.Overview) {
                val matches = top.drop(1)
                Column(Modifier.widthIn(max=1280.dp).fillMaxWidth().verticalScroll(entry.scroll).padding(Design.spacing(14.dp)),
                    verticalArrangement=Arrangement.spacedBy(Design.spacing(10.dp))) {
                    AppearanceShortcuts(model,patterns,{ choose(it) },{ preview="" })
                    if (context is org.gribble.browser.MainActivity && !(model.activeTab?.isPrivate ?: model.privateSession)) {
                        org.gribble.browser.pairing.alarms.AlarmPanel(context.pairingAlarms)
                    }
                    Text(uiText("All settings"),
                        style=Design.Font.comic(21,FontWeight.Bold),color=c.text)
                    if (BuildConfig.HAS_RENDERER) {
                        Row(Modifier.fillMaxWidth().clip(RoundedCornerShape(Design.corner(14.dp)))
                            .background(c.toolbar).clickable(enabled = !savingDesktop) {
                                openDesktop("appearance")
                            }
                            .padding(Design.spacing(14.dp)),verticalAlignment=Alignment.CenterVertically) {
                            Icon(Icons.Default.DesktopWindows,null,tint=c.accent)
                            Column(Modifier.padding(start=14.dp).weight(1f)) {
                                Text(uiText("Full settings"),style=Design.Font.comic(16,FontWeight.Bold),color=c.text)
                                Text(uiText("Edit a draft in Gribble and apply changes together"),
                                    style=Design.Font.caption,color=c.muted)
                            }
                            Icon(Icons.Default.ChevronRight,null,tint=c.muted)
                        }
                    }
                    for (row in matches.chunked(columns)) {
                        Row(Modifier.fillMaxWidth().height(IntrinsicSize.Min), horizontalArrangement=Arrangement.spacedBy(Design.spacing(10.dp))) {
                            for (category in row) {
                                val modifier=Modifier.weight(1f).fillMaxHeight().clip(RoundedCornerShape(Design.corner(14.dp)))
                                    .background(c.toolbar.copy(alpha=.96f)).clickable { choose(category) }.padding(Design.spacing(13.dp))
                                Column(modifier,verticalArrangement=Arrangement.spacedBy(5.dp)) {
                                    Icon(category.icon,null,tint=c.icon,modifier=Modifier.size(25.dp))
                                    Text(uiText(category.title),style=Design.Font.comic(16,FontWeight.Bold),color=c.text)
                                    Text(uiText(category.detail),style=Design.Font.caption,color=c.muted)
                                }
                            }
                            repeat(columns-row.size) { Spacer(Modifier.weight(1f)) }
                        }
                    }
                }
            } else key(panel) {
                val scroll = entry.scroll
                CompositionLocalProvider(LocalDestination provides entry.destination) {
                    Column(Modifier.widthIn(max=720.dp).fillMaxWidth().verticalScroll(scroll)
                        .padding(Design.spacing(14.dp)),verticalArrangement=Arrangement.spacedBy(Design.spacing(14.dp))) {
                        if (panel==Panel.Appearance) {
                            Section("Appearance") {
                                for (category in listOf(Panel.Dark,Panel.Background)) {
                                    Row(Modifier.fillMaxWidth().heightIn(min=64.dp).clickable { choose(category) },
                                        verticalAlignment=Alignment.CenterVertically) {
                                        Icon(category.icon,null,tint=c.accent)
                                        Column(Modifier.weight(1f).padding(horizontal=14.dp)) {
                                            Text(uiText(category.title),color=c.text,style=Design.Font.comic(17,FontWeight.SemiBold))
                                            Note(uiText(category.detail))
                                        }
                                        Text("›",style=Design.Font.title,color=c.accent)
                                    }
                                }
                            }
                        }
                        when (panel) {
                            Panel.Search -> SearchSettings(model,::saveEngines) { choose(Panel.Search,"Manage search engines") }
                            Panel.Downloads -> DownloadSettingsPanel(model)
                            Panel.Blocking -> BlockingSettings(model,ruleAction) { ruleAction=null }
                            Panel.Dark -> DarkSettings(model,darkAction) { darkAction=null }
                            Panel.Background -> BackgroundSettings(model,patterns,{ preview="" }) { choose(Panel.Dark) }
                            else -> PreferencePanels(panel.name,model)
                        }
                        Spacer(Modifier.height(48.dp))
                    }
                }
            }
        }
    }
}

@Composable
private fun SectionMenu(links: List<SectionLink>, desktop: (() -> Unit)?, choose: (SectionLink) -> Unit) {
    var expanded by remember { mutableStateOf(false) }
    Box {
        IconButton(onClick={ expanded=true }) {
            Icon(Icons.Default.List,uiText("Jump to section"),tint=Design.chrome().icon)
        }
        DropdownMenu(expanded=expanded,onDismissRequest={ expanded=false },containerColor=Design.chrome().toolbar) {
            if (desktop != null) {
                DropdownMenuItem(text={ Text(uiText("Open in full settings"),style=Design.Font.body,color=Design.chrome().accent) },
                    leadingIcon={ Icon(Icons.Default.DesktopWindows,null,tint=Design.chrome().accent) },
                    onClick={ expanded=false; desktop() })
                HorizontalDivider()
            }
            for (link in links) DropdownMenuItem(text={ Text(sectionTitle(link.title),style=Design.Font.body,color=Design.chrome().text) },onClick={
                expanded=false
                choose(link)
            })
        }
    }
}
