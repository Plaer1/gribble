package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import org.gribble.browser.nativePreview
import org.gribble.browser.engine.GribbleFilter
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

@Composable
internal fun PreferencePanels(page: String, model: BrowserModel) {
    val prefs = model.settings
    val context = LocalContext.current
    fun update() = model.engine.updateViews()
    when (page) {
        "Appearance" -> {
            Section("Browser theme") {
                Choice(uiText("Theme"),prefs.appearance,mapOf("system" to uiText("System"),"dark" to uiText("Dark"),"light" to uiText("Light"))) { prefs.appearance = it }
                Choice(uiText("Website appearance"),prefs.websiteScheme,mapOf("system" to uiText("System"),"light" to uiText("Light"),"dark" to uiText("Dark"))) {
                    prefs.websiteScheme=it
                    update()
                }
                Note(uiText("Ask sites for their own light or dark design. Dark Reader can recolor pages separately."))
                BrowserThemePicker(prefs)
                Choice(uiText("Bookmarks bar"),prefs.bookmarksBar,mapOf("never" to uiText("Never"),"onNewTabPage" to uiText("New tab page"),"always" to uiText("Always"))) {
                    prefs.bookmarksBar=it
                }
                Toggle(uiText("Show tab search button"),prefs.showTabSearch) { prefs.showTabSearch=it }
                Toggle(uiText("Show brand band"),prefs.showBand) { prefs.showBand = it }
                Toggle(uiText("Show loading progress"),prefs.showProgress) { prefs.showProgress = it }
                Toggle(uiText("Show phone home button"),prefs.showHome) { prefs.showHome = it }
            }
            Section("Display and video") {
                val display = androidx.compose.ui.platform.LocalView.current.display
                val rates = display?.supportedModes.orEmpty().filter {
                    it.physicalWidth == display?.mode?.physicalWidth && it.physicalHeight == display.mode.physicalHeight
                }.map { kotlin.math.round(it.refreshRate).toInt() }.filter { it in 1..240 }.distinct().sorted()
                val choices = linkedMapOf("0" to uiText("Automatic"))
                for (hz in rates) choices[hz.toString()] = "$hz Hz"
                Choice(uiText("Preferred refresh rate"), prefs.displayRate.takeIf { it in choices } ?: "0", choices) {
                    prefs.displayRate = it
                }
                Note(uiText("Android controls VSync and may override this request to save power."))
                Toggle(uiText("Sharpen upscaled video"), prefs.videoSharpen) { prefs.videoSharpen = it }
                Toggle(uiText("Blend intermediate frames"), prefs.videoBlend,
                    uiText("Adds a blended frame between low-rate frames. Fast motion may ghost.")) { prefs.videoBlend = it }
                Note(uiText("Start a video, then choose Video tools in the browser menu. Requires WebGL 2 and a readable video up to 1080p."))
            }
            Section("Page scrollbars") {
                Toggle(uiText("Always show scrollbars"),prefs.pinScrollbars,uiText("Keep scrollbars visible on scrollable pages in both engines.")) {
                    prefs.pinScrollbars = it
                    update()
                    model.engine.refreshAppearance()
                }
                Toggle(uiText("Show fading scrollbars in WebView"),prefs.scrollbars,
                    uiText("Applies when Always show scrollbars is off.")) { prefs.scrollbars = it; update() }
            }
            SiteTextSettings(model)
            Section("Browser interface") {
                Choice(uiText("Font"),prefs.interfaceFont,org.gribble.browser.data.fontChoices(prefs.colorTheme)) {
                    prefs.interfaceFont = it
                }
                Text(uiText("Gribble  Aa Bb Cc  0123456789"),style = MaterialTheme.typography.titleMedium,
                    color = org.gribble.browser.design.Design.chrome().text)
                Choice(uiText("Text size"),prefs.interfaceSize,mapOf("" to uiText("System default")) +
                    (10..24).associate { it.toString() to uiText("%1 sp", it) }) { prefs.interfaceSize = it }
                Choice(uiText("Density"),if (prefs.compact) "compact" else "regular",
                    mapOf("regular" to uiText("Regular"),"compact" to uiText("Compact"))) { prefs.compact = it == "compact" }
                Toggle(uiText("Specify edge hardness"),prefs.customEdges,uiText("Adjust the corners of tabs, fields and cards.")) { prefs.customEdges = it }
                if (prefs.customEdges) Range(uiText("Chrome roundness"),prefs.roundness.toDouble(),0.0,100.0,unit="%") {
                    prefs.roundness = it.toInt().toString()
                }
                TextButton(onClick = {
                    prefs.interfaceFont="theme"
                    prefs.interfaceSize=""
                    prefs.compact=false
                    prefs.customEdges=false
                    prefs.roundness="50"
                }) { Text(uiText("Reset browser interface")) }
            }
            DashboardSettings(model)
        }
        "Tabs" -> {
            if (org.gribble.browser.BuildConfig.HAS_RENDERER) Section("Browser engine") {
                model.activeTab?.let { Note(uiText("Current tab engine · %1", it.engineName)) }
                Choice(uiText("New tabs"),if (prefs.gribbleByDefault) "gribble" else "webview",
                    linkedMapOf("webview" to uiText("Android System WebView"),"gribble" to uiText("Gribble · Experimental"))) {
                    prefs.gribbleByDefault = it == "gribble"
                }
                Note(uiText("Applies to regular and no-history tabs. Existing tabs keep their engine. Local HTML opens in WebView."))
                if (prefs.gribbleByDefault) {
                    Note(uiText("Gribble supports HTTPS pages and GET or POST searches. Each tab uses extra memory and has its own temporary cookies. Avoid sensitive sites while testing."))
                    Note(uiText("For a site that needs WebView, choose New WebView tab in the menu."))
                }
            }
            Section("Tabs and stacks") {
                Toggle(uiText("Drag and drop tiling"),prefs.dragTiles,
                    uiText("Drag a tab icon from a tab bar onto a page. Drop near a side for columns or near the top or bottom for rows.")) {
                    prefs.dragTiles=it
                }
                Toggle(uiText("Show a title bar on each tile"),prefs.tileTitles,
                    uiText("Remove a pane from split view without closing its tab.")) { prefs.tileTitles=it }
                Choice(uiText("Tile layout"),prefs.verticalTiles.toString(), mapOf("true" to uiText("Top and bottom"),"false" to uiText("Side by side"))) { prefs.verticalTiles = it.toBoolean() }
                Choice(uiText("New tab page"),prefs.newTabMode,mapOf("dashboard" to uiText("Dashboard"),"homepage" to uiText("Homepage"),
                    "blank" to uiText("Blank page"),"specific" to uiText("Specific URL"))) { prefs.newTabMode = it }
                if (prefs.newTabMode == "specific") Field(uiText("New tab URL"),prefs.newTabAddress) { prefs.newTabAddress = it }
                val address = when (prefs.newTabMode) {
                    "specific" -> prefs.newTabAddress
                    "homepage" -> prefs.homepage
                    else -> null
                }
                if (address != null && org.gribble.browser.data.startupAddress(address) == null)
                    Note(uiText("Enter a valid website address to replace the dashboard."))
            }
            TabSettings(model)
            Section("Startup") {
                Choice(uiText("On launch"),prefs.startup,mapOf("dashboard" to uiText("Dashboard"),"start" to uiText("Custom start page"),"home" to uiText("Home page"),"restore" to uiText("Previous session"),"pages" to uiText("Specific pages"))) {
                    prefs.startup = it
                    if (it != "restore") prefs.savedSession = ""
                    model.saveSession()
                }
                if (prefs.startup == "start") {
                    Field(uiText("Start page URL"),prefs.startPage) { prefs.startPage = it }
                    if (org.gribble.browser.data.startupAddress(prefs.startPage)==null)
                        Note(uiText("Enter a website address, about:blank or about:newtab."))
                }
                Field(uiText("Home page"),prefs.homepage) { prefs.homepage = it }
                if (prefs.homepage.isNotBlank() && org.gribble.browser.data.startupAddress(prefs.homepage)==null)
                    Note(uiText("Enter a website address. An invalid home page opens the dashboard."))
                if (prefs.startup == "pages") {
                    Field(uiText("Up to 32 addresses, one per line"),prefs.launchPages,true) { prefs.launchPages = it }
                    if (prefs.launchPages.lines().any { it.isNotBlank() && org.gribble.browser.data.startupAddress(it)==null })
                        Note(uiText("Gribble skips invalid addresses when it starts."))
                }
                if (prefs.startup == "restore") Toggle(uiText("Load restored WebView tabs when selected"),prefs.lazyRestore) { prefs.lazyRestore=it }
                if (prefs.startup == "restore") {
                    Note(uiText("When Gribble goes into the background, it saves regular WebView HTTPS addresses, stacks and split layouts. Visible panes load at launch. No-history tabs stay out of the session."))
                    if (org.gribble.browser.BuildConfig.HAS_RENDERER) {
                        Toggle(uiText("Reopen Gribble tabs"),prefs.restoreGribble,
                            uiText("Save regular Gribble HTTPS addresses too. Visible panes load at launch. Other Gribble tabs load on selection. Each starts with fresh cookies.")) {
                            model.updateGribbleRestore(it)
                        }
                        if (prefs.restoreGribble) Toggle(uiText("Restore Back and Forward"),prefs.restoreGribbleHistory,
                            uiText("Save up to 32 regular HTTPS addresses per Gribble tab. Skips form submissions and page contents."),
                            model::updateGribbleHistory)
                    }
                }
            }
        }
        "Memory" -> Section("Background tabs") {
            Toggle(uiText("Pause hidden pages"),prefs.suspendHidden,uiText("Ask WebView to pause processing when a page leaves the screen.")) { prefs.suspendHidden=it; update() }
            val intervals = linkedMapOf("0" to uiText("Never"),"5" to uiText("5 minutes"),"15" to uiText("15 minutes"),"30" to uiText("30 minutes"),"60" to uiText("1 hour"),"120" to uiText("2 hours"),
                "240" to uiText("4 hours"),"480" to uiText("8 hours"))
            var custom by remember { mutableStateOf(prefs.discardMinutes !in intervals) }
            Choice(uiText("Discard inactive tabs after"),if (custom) "custom" else prefs.discardMinutes,
                intervals + ("custom" to uiText("Custom interval"))) {
                custom=it=="custom"
                if (!custom) prefs.discardMinutes=it
            }
            if (custom) {
                var minutes by remember(prefs.discardMinutes) { mutableStateOf(prefs.discardMinutes) }
                Field(uiText("Custom interval in minutes"),minutes) { if (it.length<=5 && it.all(Char::isDigit)) minutes=it }
                val number = minutes.toIntOrNull() ?: 0
                if (number !in 1..10080) Note(uiText("Enter 1 to 10080 minutes."))
                TextButton(enabled=number in 1..10080 && minutes!=prefs.discardMinutes,
                    onClick={prefs.discardMinutes=number.toString()}) { Text(uiText("Apply interval")) }
            }
            Note(uiText("Gribble releases the page and keeps its Hub and history. Tabs with edits, recent audio or POST history stay open. Sleeping pages reload when selected."))
            Note(uiText("WebView may lose history. Automatic checks can miss activity. Manual discard skips WebView edit and playback checks."))
            TextButton(onClick = {
                model.discardInactive(0) { count ->
                    val message = if (count == 1) uiText("Discarded 1 tab") else uiText("Discarded %1 tabs", count)
                    android.widget.Toast.makeText(context,message,android.widget.Toast.LENGTH_SHORT).show()
                }
            }) { Text(uiText("Discard inactive tabs now")) }
            Note(uiText("%1 tabs open across %2 stacks", model.tabs.size, model.stacks.size))
            TextButton(onClick = { model.open(ChromePage.TaskManager) }) { Text(uiText("Task manager · Tabs and processes")) }
            val hasWebView = model.tabs.any { model.engine.webViewForTab(it.id) != null }
            TextButton(enabled = hasWebView, onClick = {
                model.engine.clearCache(includeDisk = false)
                android.widget.Toast.makeText(context,uiText("Memory cache cleared"),android.widget.Toast.LENGTH_SHORT).show()
            }) { Text(uiText("Clear WebView memory cache")) }
        }
        "Mouse" -> Section("Web context menu") {
            Toggle(uiText("Radial menu"),prefs.radialMenu,uiText("Hold text to select it. Hold a selection, image or blank space to open the radial menu.")) { prefs.radialMenu=it }
            if (prefs.radialMenu) {
                Range(uiText("Menu diameter"),prefs.radius.toDouble(),204.0,336.0,4.0,uiText(" dp")) { prefs.radius=it.toInt().toString() }
                Toggle(uiText("Show labels when space allows"),prefs.radialLabels) { prefs.radialLabels=it }
                Toggle(uiText("Counterclockwise order"),prefs.radialReverse) { prefs.radialReverse=it }
                Note(uiText("Open and Copy appear on links. Back, Reload and Theme appear on pages. Keep at least one shared action."))
                val commands = prefs.radialCommands
                val hidden = prefs.hiddenCommands.split(",").filter { it.isNotEmpty() }.toSet()
                val shared = setOf("Bookmark","Share","New tab","Close tab")
                for ((index, command) in commands.withIndex()) key(command) {
                    Row(verticalAlignment = androidx.compose.ui.Alignment.CenterVertically) {
                        Checkbox(command !in hidden, enabled = command !in shared || command in hidden || (shared-hidden).size > 1,
                            onCheckedChange = { prefs.hiddenCommands = (if (it) hidden-command else hidden+command).joinToString(",") })
                        Text(if (command == "Theme") uiText("Dark Reader") else uiText(command), Modifier.weight(1f))
                        fun move(to: Int) {
                            val order = commands.toMutableList()
                            order.add(to,order.removeAt(index))
                            prefs.commandOrder = order.joinToString(",")
                        }
                        IconButton(enabled=index>0,onClick={move(index-1)}) { Text("↑") }
                        IconButton(enabled=index<commands.lastIndex,onClick={move(index+1)}) { Text("↓") }
                    }
                }
                TextButton(onClick = {
                    prefs.radius="264";prefs.radialReverse=false;prefs.radialLabels=false
                    prefs.commandOrder="";prefs.hiddenCommands=""
                }) { Text(uiText("Restore radial defaults")) }
            }
        }
        "Privacy" -> {
            var showPolicy by remember { mutableStateOf(false) }
            TextButton(onClick = { showPolicy = !showPolicy }) {
                Text(uiText(if (showPolicy) "Hide privacy policy" else "Privacy policy"))
            }
            if (showPolicy) {
                val policy = remember { context.assets.open("privacy.txt").bufferedReader().use { it.readText() } }
                androidx.compose.foundation.text.selection.SelectionContainer { Text(policy) }
            }
            Section("History and cookies") {
                Toggle(uiText("Skip history for new tabs"),model.privateSession,uiText("No-history tabs stay out of History, Reopen and session restore."),model::updatePrivateSession)
                if (org.gribble.browser.BuildConfig.HAS_RENDERER)
                    Note(uiText("Each no-history Gribble tab has separate temporary cookies and site storage. Temporary files can remain until cleanup. Bookmarks and downloads you save are kept."))
                Note(if (model.engine.isolatedSessions)
                    uiText("No-history WebView tabs share cookies and site storage only with each other. Closing the last one ends that session. WebView may finish deleting data later.")
                    else uiText("This WebView shares cookies and site storage with regular WebView tabs. Only history is skipped."))
                val count=model.tabs.count { it.isPrivate }
                if (count>0) TextButton(onClick=model.tabControls::endPrivateSession) {
                    Text(uiText("Close all no-history tabs (%1)", count))
                }
                Toggle(uiText("Global Privacy Control"),prefs.globalPrivacyControl,
                    if (org.gribble.browser.engine.profileHeadersSupported())
                        uiText("Ask websites not to sell or share your data. Reload open pages after changing.")
                    else uiText("Limited support. Gribble requests privacy on direct address loads and signals compatible pages. Other requests may omit the header.")) {
                    prefs.globalPrivacyControl=it
                    update()
                }
                if (org.gribble.browser.BuildConfig.HAS_RENDERER)
                    Note(uiText("The cookie switches apply to WebView. Each Gribble tab keeps separate cookies until you clear them, restart the tab or close it."))
                Toggle(uiText("Accept cookies"),prefs.acceptCookies,change=model::updateAcceptCookies)
                if (prefs.acceptCookies) Toggle(uiText("Third-party cookies"),prefs.acceptThirdPartyCookies,change=model::updateAcceptThirdPartyCookies)
            }
            Section("Automatic connections") {
                Toggle(uiText("Allow automatic connections"),prefs.automaticConnections,
                    uiText("Allow dashboard weather, filter updates and Dark Reader checks. Manual updates stay available.")) {
                    prefs.automaticConnections=it
                }
                if (prefs.automaticConnections) {
                    Toggle(uiText("Dark Reader compatibility updates"),prefs.allowDataChecks,uiText("Check GitHub at the interval set in Dark Reader.")) {
                        prefs.allowDataChecks=it
                    }
                    Toggle(uiText("Filter list updates"),prefs.autoFilters,uiText("Check each enabled list daily while browsing.")) {
                        prefs.autoFilters=it
                    }
                } else Note(uiText("Automatic checks are paused. Your selections are saved."))
            }
            Section("Clear browsing data") {
                var history by remember { mutableStateOf(true) }
                var downloads by remember { mutableStateOf(false) }
                var storage by remember { mutableStateOf(false) }
                var cache by remember { mutableStateOf(false) }
                var confirm by remember { mutableStateOf(false) }
                var range by remember { mutableStateOf(HistoryRange.All) }
                Choice(uiText("Time range"),range.name,HistoryRange.entries.associate { it.name to it.label }) {
                    range=HistoryRange.valueOf(it)
                    storage=false
                    cache=false
                }
                Toggle(uiText("Browsing history"),history,uiText("Includes recently closed tabs and the blocking log. Open tabs stay open.")) { history=it }
                Toggle(uiText("Download history"),downloads,uiText("Downloaded files stay on your device. Older undated records require All time.")) { downloads=it }
                if (range != HistoryRange.All)
                    Note(uiText("Site data and cache for this range cover open Gribble tabs only. Choose All time to include WebView."))
                Toggle(uiText("Cookies and site storage"),storage,uiText("This can sign you out.")) { storage=it }
                Toggle(uiText("Cached files"),cache) { cache=it }
                Button(enabled=history || downloads || storage || cache,onClick={confirm=true}) { Text(uiText("Clear selected data…")) }
                if (confirm) RemovalReview(model, DataRemoval(range,history,downloads,storage,cache)) { confirm=false }
            }
        }
        "Permissions" -> {
            SiteAccessSettings(model)
            Section("Websites") {
                Toggle("JavaScript",prefs.javaScriptEnabled,uiText("Reload after changing."),model::updateJavaScript)
                Toggle(uiText("Site storage"),prefs.domStorageEnabled,uiText("Applies to WebView tabs."),change=model::updateDomStorage)
                Toggle(uiText("Load images"),prefs.images) { prefs.images=it; update() }
                Toggle(uiText("Request desktop sites"),model.isDesktopMode,change=model::updateDesktopMode)

            }
            Section("Scripts and styles") {
                Note(uiText("Enable JavaScript and reload the page to apply changes."))
                Toggle(uiText("Comic Clankify Everything!"),prefs.comicStyle,change=model::updateComicStyle)
                Toggle(uiText("GitHub file list"),prefs.github) { prefs.github=it }
                Toggle(uiText("YouTube windowed fullscreen"),prefs.youtube) { prefs.youtube=it }
                TextButton(onClick={model.open(ChromePage.UserScripts)}) { Text(uiText("Edit user script")) }
                Toggle(uiText("Run my script automatically"),prefs.autoScripts,uiText("Applies on every HTTPS page, including signed-in sites.")) { prefs.autoScripts=it }
            }
        }
        "Languages" -> {
            WebsiteLanguageSettings(model)
            Section("Translation") {
                Choice(uiText("Translate into"),model.translateLang,org.gribble.browser.translationTargets,model::updateTranslateLang)
                Note(uiText("Translation sends the current page address to Google Translate."))
                Button(enabled=model.activeTab?.url?.startsWith("https://")==true,onClick={model.translateActive();model.closePage()}) { Text(uiText("Translate current page")) }
            }
        }
        "Feedback" -> FeedbackSettings(model)
        "Advanced" -> {
            if (org.gribble.browser.BuildConfig.HAS_RENDERER) {
                CacheSettings(model)
                DnsSettings(model)
            }
            DeveloperTools(model)
        }
    }
}

@Composable
private fun CacheSettings(model: BrowserModel) {
    val prefs = model.settings
    val saved = prefs.diskCacheMiB.toLong()
    val wholeGiB = saved % 1024L == 0L
    var unit by remember(saved) { mutableStateOf(if (wholeGiB) "GiB" else "MiB") }
    var amount by remember(saved) { mutableStateOf((if (wholeGiB) saved / 1024 else saved).toString()) }
    val limit = org.gribble.browser.data.cacheLimitMiB(amount,unit == "GiB")
    Section("Gribble disk cache") {
        Note(uiText("Each regular Gribble tab has its own HTTP cache. Gribble can use less when storage is low. No-history tabs skip this cache. WebView manages its own limit."))
        Field(uiText("Maximum disk cache size"),amount) { if (it.length <= 13 && it.all { c -> c in '0'..'9' }) amount = it }
        Choice(uiText("Unit"),unit,mapOf("MiB" to "MiB","GiB" to "GiB")) { unit = it }
        if (limit == null) Note(uiText("Enter a positive whole number within the disk cache limit."))
        TextButton(enabled = limit != null && limit != saved, onClick = {
            prefs.diskCacheMiB = requireNotNull(limit).toString()
            model.engine.updateViews()
        }) { Text(uiText("Apply cache limit")) }
    }
}

@Composable
private fun DeveloperTools(model: BrowserModel) {
    val prefs = model.settings
    val context = LocalContext.current
    Section("Developer tools") {
        if (org.gribble.browser.BuildConfig.HAS_RENDERER) {
            TextButton(onClick={
                val tab = model.activeTab
                context.startActivity(context.nativePreview(tab?.url,tab?.isPrivate != false))
            }) { Text(uiText("Open Gribble native preview")) }
            Note(uiText("Choose the default engine in Tabs and startup. Gribble tabs use regular history, separate temporary cookies and extra memory. For a separate temporary preview, enter an HTTPS address here and tap Go. The preview uses your appearance, JavaScript, website languages and autoplay settings. Cookies are temporary. The preview uses your blocking settings from when it opened. Close it to end the temporary session."))
        }
        Toggle(uiText("Show Debug menu"),prefs.debugMenu,uiText("Put inspection shortcuts at the top of the browser menu.")) { prefs.debugMenu=it }
        Toggle(uiText("Show tab performance monitor"),prefs.tabMonitor,uiText("Gribble shows CPU, memory, transfer rates and frame rate. WebView tabs show page timing and resource count with JavaScript enabled.")) { prefs.tabMonitor=it }
        Toggle(uiText("Remote debugging"),prefs.remoteDebugging,uiText("Allow inspection of pages from a connected computer."),model::updateRemoteDebugging)
        TextButton(onClick={model.open(ChromePage.DevTools)}) { Text(uiText("Console and DOM inspector")) }
        Note(uiText("Gribble Android · %1\nNative Gribble appearance policy and LibFetch filtering", model.engine.version))
        TextButton(onClick={model.open(ChromePage.Help)}) { Text(uiText("Help and about")) }
    }
}

enum class HistoryRange(private val english: String) {
    Hour("Last hour"), FourHours("Last 4 hours"), Today("Today"), All("All time");

    val label: String get() = uiText(english)

    fun start(now: java.time.ZonedDateTime = java.time.ZonedDateTime.now()): Long { return when(this) {
        Hour -> now.minusHours(1)
        FourHours -> now.minusHours(4)
        Today -> now.toLocalDate().atStartOfDay(now.zone)
        All -> return Long.MIN_VALUE
    }.toInstant().toEpochMilli() }
}
