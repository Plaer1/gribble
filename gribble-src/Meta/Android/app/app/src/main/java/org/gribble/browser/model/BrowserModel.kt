package org.gribble.browser.model

import org.gribble.browser.uiText
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.TextFieldValue
import androidx.lifecycle.viewModelScope
import android.app.Application
import org.gribble.browser.data.appearanceHost
import org.gribble.browser.data.HistoryRemoval
import org.gribble.browser.engine.excluding
import org.gribble.browser.engine.navigationHistory
import org.gribble.browser.data.setTextSize
import org.gribble.browser.data.textSize
import org.gribble.browser.data.SearchRequest
import org.gribble.browser.data.newTabTarget
import org.gribble.browser.data.startupAddress
import org.gribble.browser.data.MAX_STARTUP_PAGES
import org.gribble.browser.data.engineRequest
import org.gribble.browser.data.Provider
import org.gribble.browser.data.allProviders
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import org.gribble.browser.data.LibraryStore
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.GribbleEngineBox
import org.gribble.browser.data.blockingSite
import org.gribble.browser.data.exemptSites

/** Full-screen chrome pages (desktop WebUI pages, mobile stack destinations). */
enum class ChromePage {
    None,
    Bookmarks,
    History,
    Downloads,
    Settings,
    Help,
    TaskManager,
    TabSearch,
    UserScripts,
    DevTools,
    Translate,
}

/**
 * Observable browser state for Compose. The engine is the source of truth for
 * tabs; this object mirrors what the UI needs each frame.
 *
 * Quiet, no missing info: `activeTabId` is -1 until the engine reports a tab.
 * Extends [AndroidViewModel] so the engine and library stores survive
 * configuration changes; [onCleared] destroys the engine.
 */
class BrowserModel(app: Application) : AndroidViewModel(app) {
    val engine = GribbleEngineBox()
    val library = LibraryStore(app)
    val settings = UserSettings(app)
    internal val darkDrafts = DarkDrafts()
    internal val compatibility = CompatibilityUpdates(app,settings,viewModelScope,engine::refreshAppearance)
    val filterLists = SubscriptionManager(app,settings,viewModelScope,engine)

    var tabs by mutableStateOf<List<GribbleEngineBox.Tab>>(emptyList())
        private set
    val mixedEngines by androidx.compose.runtime.derivedStateOf { tabs.any { it.native } && tabs.any { !it.native } }
    var stacks by mutableStateOf<List<GribbleEngineBox.Stack>>(emptyList())
        private set
    var activeTabId by mutableStateOf(-1)
        private set
    internal var scheduleActive by mutableStateOf<Boolean?>(null)
    var addressValue by mutableStateOf(TextFieldValue())
        private set
    var addressFieldText: String
        get() = addressValue.text
        set(value) {
            if (addressValue.text != value) addressValue = TextFieldValue(value, TextRange(value.length))
        }

    fun editAddress(value: TextFieldValue) {
        if (value.text != addressValue.text) typedAddress = true
        addressValue = value
    }

    internal data class NewTabFocus(val id: Int, val page: Boolean)
    internal var newTabFocus by mutableStateOf<NewTabFocus?>(null)

    private fun requestNewTabFocus(id: Int) {
        val page = settings.focusPageOnNewTab
        if (!page) addressValue = TextFieldValue(addressFieldText, TextRange(0, addressFieldText.length))
        newTabFocus = NewTabFocus(id, page)
    }

    var isEditingAddress by mutableStateOf(false)
    var typedAddress by mutableStateOf(false)
    var searchExpanded by mutableStateOf(false)
    var retainedSearch by mutableStateOf("")
    var localTabMode by mutableStateOf<Boolean?>(null)
        private set

    fun addressFocus(focused: Boolean) {
        isEditingAddress=focused
        if (!focused) {
            typedAddress=false
            addressFieldText=activeTab?.url.orEmpty()
        }
    }
    var loadProgress by mutableStateOf(0.0)
        private set
    var isLoading by mutableStateOf(false)
        private set
    internal val pageFind = PageFind(this)
    val isFinding get() = pageFind.visible
    var contentBlocking by mutableStateOf(settings.blockContent)
        private set
    var isDesktopMode by mutableStateOf(settings.requestDesktopSite)
        private set
    var showTabsSheet by mutableStateOf(false)
    var showMenu by mutableStateOf(false)
    var openPage by mutableStateOf(ChromePage.None)
    private var httpsDownload by mutableStateOf<org.gribble.browser.DownloadOffer?>(null)
    internal val pendingDownload get() = engine.blobs.pending?.let { org.gribble.browser.DownloadOffer(it.origin,it.name,it.privateSession) } ?: httpsDownload
    fun dismissDownload() {
        engine.blobs.cancel()
        httpsDownload = null
    }
    var lastErrorMessage by mutableStateOf<String?>(null)

    val activeTab: GribbleEngineBox.Tab?
        get() = tabs.firstOrNull { it.id == activeTabId }

    val canGoBack: Boolean
        get() = activeTab?.canGoBack ?: false

    val canGoForward: Boolean
        get() = activeTab?.canGoForward ?: false

    /** Tabs with `stackId == 0`, in engine list order. */
    val unstackedTabs: List<GribbleEngineBox.Tab>
        get() = tabs.filter { it.stackId == 0 }

    /** Member tabs of [stackId], in engine list order. */
    fun tabsInStack(stackId: Int): List<GribbleEngineBox.Tab> =
        tabs.filter { it.stackId == stackId }

    private val unread = androidx.compose.runtime.mutableStateMapOf<Int, Boolean>()
    internal fun showsUnread(id: Int) = settings.showUnread && unread[id] == true

    internal val tabControls = TabController(this)
    var transientNotes by mutableStateOf("")

    init {
        engine.bindSettings(settings)
        engine.handleMagnet(::offerTorrent)
        engine.handleDownloads { offer -> if (pendingDownload == null && torrentSource == null) httpsDownload = offer }
        engine.onDocumentTitleUpdate = { id ->
            if (settings.detectTabTitles && id != activeTabId && id !in tiledIds)
                unread[id] = true
        }
        engine.onTabsChanged = { list ->
            if (list.size < tabs.size) {
                if (list.none { it.isPrivate } && tabs.any { it.isPrivate }) {
                    transientNotes = ""
                    if (httpsDownload?.privateSession == true) httpsDownload = null
                    org.gribble.browser.downloads.DownloadQueue.endPrivateSession()
                }
                val remaining = list.map { it.id }.toSet()
                tiles=tiles?.retain(remaining) as? Tile.Pairing
                tabControls.removed(remaining)
                unread.keys.toList().filterNot { it in remaining }.forEach { unread.remove(it) }
            }
            if (isFinding && list.none { it.id == activeTabId && !it.isLoading && (!it.native || engine.nativeTabs[it.id]?.ready == true) }) endFind()
            tabs = list
            if (activeTabId == -1 && list.isNotEmpty()) {
                activeTabId = list.first().id
                addressFieldText = list.first().url
            }
            val active = list.firstOrNull { it.id == activeTabId }
            when {
                active != null -> {
                    if (!isEditingAddress) addressFieldText = active.url
                    isLoading = active.isLoading
                    if (active.native && (active.isLoading || engine.nativeTabs[active.id]?.problem?.isNotEmpty() == true)) picking = null
                }
                list.isNotEmpty() -> {
                    activeTabId = list[0].id
                    unread.remove(activeTabId)
                    if (activeTabId !in tiledIds) closeSplit()
                    addressFieldText = list[0].url
                }
                else -> {
                    activeTabId = -1
                    addressFieldText = ""
                }
            }
        }
        engine.onStacksChanged = { list ->
            stacks = list
        }
        engine.onUrlChanged = { id, url ->
            if (id == activeTabId && isFinding) endFind()
            if (id == activeTabId) { picking = null; pickingImage = false }
            tabControls.forgetPreview(id)
            if (id == activeTabId && !isEditingAddress) addressFieldText = url
        }
        engine.onLoadProgress = { id, progress ->
            if (id == activeTabId) {
                loadProgress = progress
                isLoading = progress < 1
            }
        }
        engine.onLoadFinished = { id, result ->
            if (id == activeTabId) {
                isLoading = false
                loadProgress = 1.0
            }
            val t = tabs.firstOrNull { it.id == id }
            if (result == 0 && t != null && !t.isPrivate && t.url.startsWith("https://")) library.addHistory(t.title, t.url)
        }
        engine.onHistoryChanged = { _, _ ->
            // Compose reads canGoBack/canGoForward from the tabs snapshot.
            // Force a tab refresh so the snapshot's flags are re-read.
            tabs = tabs.toList()
        }
        engine.onPageMessage = { _, level, message ->
            if (level >= 2) lastErrorMessage = message
        }
    }

    fun start() {
        if (tabs.isNotEmpty()) return
        when (settings.startup) {
            "restore" -> restoreSession()
            "home" -> startupAddress(settings.homepage)?.let { newTab(it) }
            "start" -> startupAddress(settings.startPage)?.let { newTab(it) }
            "pages" -> {
                val pages = settings.launchPages.lineSequence().mapNotNull(::startupAddress).take(MAX_STARTUP_PAGES).toList()
                pages.forEachIndexed { index, address ->
                    if (settings.tabLoadPolicy == "on-open") newTab(address)
                    else {
                        val target = address.takeIf { it.startsWith("https://",true) || it=="about:blank" }
                        createPage(target,settings.privateSession,deferred=index != pages.lastIndex && deferBackgroundTab())
                    }
                }
                if (settings.tabLoadPolicy != "on-open") {
                    tabs.lastOrNull()?.let { selectTab(it.id) }
                }
            }
        }
        if (tabs.isEmpty()) newTab("")
    }

    fun updateGribbleRestore(enabled: Boolean) {
        settings.restoreGribble = enabled
        saveSession()
    }

    fun updateGribbleHistory(enabled: Boolean) {
        settings.restoreGribbleHistory = enabled
        saveSession()
    }

    fun saveSession() {
        engine.regularNativeTabs.forEach { it.syncHistory() }
        if (settings.startup != "restore") return
        var historyBudget = 512 * 1024
        val snapshot = org.json.JSONArray()
        val rows = mutableMapOf<Int,Int>()
        for (tab in tabControls.strip.filter { (!it.native || settings.restoreGribble) && !it.isPrivate && it.url.startsWith("https://") }) {
            val stack = stacks.firstOrNull { it.id == tab.stackId }
            rows[tab.id] = snapshot.length()+1
            snapshot.put(org.json.JSONObject().put("url",tab.url).put("gribble",tab.native).put("active",tab.id == activeTabId)
                .put("muted",engine.audio.muted(tab.id))
                .put("deferred",tab.sleeping && !tab.native && settings.tabLoadPolicy!="on-open")
                .put("displayTitle",tabControls.alias(tab.id)).put("pinned",tab.id in tabControls.pins).put("lastUsed",tabControls.timestamp(tab.id))
                .put("stack",tab.stackId).put("name",stack?.name).put("color",stack?.colorIndex)
                .put("collapsed",stack?.collapsed))
            if (tab.native) engine.nativeTabs[tab.id]?.savedHistory()?.let { history ->
                val bytes = history.toString().toByteArray().size
                if (bytes <= historyBudget) {
                    snapshot.getJSONObject(snapshot.length()-1).put("navigation",history)
                    historyBudget -= bytes
                }
            }
        }
        if (activeTabId !in rows) tiledIds.firstNotNullOfOrNull { rows[it] }?.let { slot ->
            snapshot.getJSONObject(slot-1).put("active",true)
        }
        TileSession.save(tiles,rows,activeTabId)?.let { layout ->
            snapshot.getJSONObject(0).put("tiling",layout)
        }
        settings.savedSession = snapshot.toString()
    }

    private fun restoreSession() {
        val saved = runCatching { org.json.JSONArray(settings.savedSession) }.getOrNull() ?: return
        val restoredIds = mutableMapOf<Int,Int>()
        val groups = mutableMapOf<Int,Int>()
        val collapsed = mutableSetOf<Int>()
        var selected = -1
        for (i in 0 until saved.length()) {
            val row = saved.optJSONObject(i) ?: continue
            val gribble = row.optBoolean("gribble")
            if (gribble && (!settings.restoreGribble || !org.gribble.browser.BuildConfig.HAS_RENDERER)) continue
            val url = row.optString("url")
            val defer = !row.optBoolean("active") && (deferBackgroundTab() ||
                (row.optBoolean("deferred") && settings.tabLoadPolicy != "on-open"))
            if (!url.startsWith("https://") || !engine.restoreTab(url,gribble,settings.lazyRestore || defer,row.optBoolean("muted"))) continue
            restoredIds[i+1] = tabs.last().id
            if (gribble) engine.nativeTabs[tabs.last().id]?.restoreHistory(row.optJSONArray("navigation"))
            val group = row.optInt("stack")
            val id = if (group == 0) 0 else groups.getOrPut(group) { createStack(row.optString("name"),row.optInt("color")) }
            if (row.has("displayTitle")) tabControls.rename(tabs.last().id,row.getString("displayTitle"))
            tabControls.restore(tabs.last().id,row.optBoolean("pinned"),row.optLong("lastUsed"))
            if (id != 0) engine.assignTabToStack(tabs.last().id,id)
            if (row.optBoolean("collapsed")) collapsed += id
            if (row.optBoolean("active")) selected = tabs.last().id
        }
        collapsed.forEach { setStackCollapsed(it,true) }
        val layout = TileSession.restore(saved.optJSONObject(0)?.optJSONObject("tiling"),
            saved.length(),restoredIds,selected)
        if (layout!=null) {
            tiles=layout.tree as? Tile.Pairing
            layout.tree.ids.filterNot { it==layout.focus }.forEach(::revealPane)
            selectTab(layout.focus)
        } else if (tabs.isNotEmpty()) selectTab(if (selected > 0) selected else tabs.first().id)
    }

    val gribbleDefault get() = org.gribble.browser.BuildConfig.HAS_RENDERER && settings.gribbleByDefault

    fun openNativeTab(focusNewTab: Boolean = false) {
        showMenu = false
        closeSplit()
        if (engine.createNativeTab(isPrivate=settings.privateSession)) {
            val id = tabs.last().id
            tabControls.inserted(id,null,false)
            selectTab(id)
            if (focusNewTab) requestNewTabFocus(id)
        }
    }

    // A live WebView reserves a slot immediately, before the first progress callback.
    private fun deferBackgroundTab() = when (settings.tabLoadPolicy) {
        "on-focus" -> true
        "after-threshold" -> engine.residentTabCount() >= settings.effectiveTabThreshold
        else -> false
    }

    private fun createPage(target: String?, privateTab: Boolean, gribble: Boolean = gribbleDefault,
                           deferred: Boolean = false): Boolean =
        if (gribble) engine.createNativeTab(target.orEmpty(),privateTab)
        else engine.newTab(target,privateTab,deferred)

    fun newTab(url: String? = null, isPrivate: Boolean = settings.privateSession,
               stackId: Int = if (settings.inheritStack || settings.tabPosition=="stack-related") activeTab?.stackId ?: 0 else 0,
               source: Int? = null, duplicate: Boolean = false, gribble: Boolean = gribbleDefault,
               focusNewTab: Boolean = url == null) {
        if (stackId != 0 && stacks.none { it.id == stackId }) return
        closeSplit()
        val target = (url ?: settings.newTabTarget())?.takeIf {
            it == "about:blank" || it.startsWith("https://", ignoreCase = true)
        }
        if (!createPage(target,isPrivate,gribble)) return
        val id = tabs.last().id
        if (stackId != 0) {
            engine.assignTabToStack(id, stackId)
            engine.setStackCollapsed(stackId, false)
        }
        tabControls.inserted(id,source,duplicate)
        selectTab(id)
        if (focusNewTab) requestNewTabFocus(id)
    }

    var privateSession by mutableStateOf(settings.privateSession)
        private set

    fun updatePrivateSession(on: Boolean) {
        privateSession = on
        settings.privateSession = on
    }

    internal var tiles by mutableStateOf<Tile?>(null)
        private set
    internal val tiledIds get() = tiles?.ids.orEmpty()
    val splitTabId get() = tiledIds.firstOrNull { it!=activeTabId } ?: 0
    internal fun resizeTile(path: String, ratio: Float) {
        if (ratio.isFinite()) tiles=tiles?.resize(path,ratio)
    }

    private val idleSince = mutableMapOf<Int,Long>()
    fun discardInactive(minutes: Int, complete: ((Int) -> Unit)? = null): Int {
        val now = android.os.SystemClock.elapsedRealtime()
        idleSince.keys.retainAll(tabs.map { it.id }.toSet())
        var count = 0
        var outstanding = 1
        fun finished(released: Boolean) {
            if (released) count++
            if (--outstanding == 0) complete?.invoke(count)
        }
        for (tab in tabs) {
            val id = tab.id
            fun protected() = id == activeTabId || id in tiledIds || id in tabControls.pins ||
                (minutes > 0 && engine.audio.hasPlayback(id)) || id == tabControls.editingAddress
            if (protected() || tab.isLoading || tab.sleeping) {
                idleSince.remove(id)
                continue
            }
            val since = idleSince.getOrPut(id) { now }
            if (now - since < minutes * 60000L) continue
            fun stillIdle() = idleSince[id] == since && !protected() &&
                (minutes == 0 || settings.discardMinutes.toIntOrNull() == minutes)
            val page = engine.nativeTabs[id]
            if (page != null) {
                outstanding++
                page.requestDiscard(::stillIdle,::finished)
            } else if (minutes == 0) {
                if (engine.discard(id)) count++
            } else {
                engine.checkBeforeDiscard(id,::stillIdle)
            }
        }
        finished(false)
        return count
    }

    private fun acceptsSearch(request: SearchRequest.Remote, gribble: Boolean): Boolean {
        if (!gribble) return true
        if (request.address.startsWith("https://",true) && org.gribble.browser.nativeAddress(request.address) != null &&
            org.gribble.browser.engine.NativeTab.acceptsForm(request.form)) return true
        android.widget.Toast.makeText(getApplication<Application>(),
            uiText("Check the HTTPS search address and form. Gribble accepts up to 4 MiB of encoded fields."),
            android.widget.Toast.LENGTH_LONG).show()
        return false
    }

    internal fun searchSelection(source: Int, request: SearchRequest.Remote, background: Boolean) {
        if (!acceptsSearch(request,gribbleDefault)) return
        // POST requests must go directly to load(), never through the saved URL queue.
        if (background && request.form == null && deferBackgroundTab()) {
            openSelectionTab(source,true,request.address)
            return
        }
        val id = openSelectionTab(source,background) ?: return
        engine.load(request.address,id,request.form)
    }

    internal fun openSelectionTab(source: Int, background: Boolean, deferredAddress: String? = null): Int? {
        val tab = tabs.firstOrNull { it.id == source } ?: return null
        if (!createPage(deferredAddress ?: "",tab.isPrivate,deferred = deferredAddress != null)) return null
        val id = tabs.last().id
        if (tab.stackId != 0 && (settings.inheritStack || settings.tabPosition == "stack-related"))
            engine.assignTabToStack(id,tab.stackId)
        tabControls.inserted(id,source,false)
        if (background) unread[id] = true else {
            closeSplit()
            selectTab(id)
        }
        return id
    }

    fun openLink(url: String, privateTab: Boolean, stack: Int, source: Int = activeTabId) {
        val group = if (settings.inheritStack || settings.tabPosition=="stack-related") stack else 0
        if (group != 0 && stacks.none { it.id == group }) return
        if (!settings.backgroundLinks) return newTab(url,privateTab,group,source)
        if (!url.startsWith("https://") || !createPage(url,privateTab,deferred = deferBackgroundTab())) return
        val id = tabs.last().id
        unread[id] = true
        if (group != 0) engine.assignTabToStack(id,group)
        tabControls.inserted(id,source,false)
    }

    private fun revealPane(id: Int) {
        idleSince.remove(id)
        engine.wake(id)
        unread.remove(id)
    }

    fun openInSplit(tabId: Int) {
        if (activeTab==null || tabId==activeTabId || tabs.none { it.id==tabId }) return
        revealPane(tabId)
        tiles=Tile.Pairing(Tile.Page(activeTabId),Tile.Page(tabId),settings.verticalTiles)
    }

    internal fun tilePartner(source: Int, pane: Int, drag: Boolean=true): Int? {
        if ((drag && !settings.dragTiles) || source in tabControls.pins || tabControls.selection.isNotEmpty() ||
            tiledIds.size>=64 || source in tiledIds || tabs.none { it.id==source && it.url.isNotEmpty() }) return null
        if (tiles!=null && pane !in tiledIds || tiles==null && pane!=activeTabId) return null
        if (pane==source) return tabControls.strip.firstOrNull { it.id!=source && it.url.isNotEmpty() }?.id
        return pane.takeIf { tabs.any { it.id==pane && it.url.isNotEmpty() } }
    }

    internal fun dropTile(source: Int, pane: Int, vertical: Boolean, drag: Boolean=true) {
        val target=tilePartner(source,pane,drag) ?: return
        showTabsSheet=false
        revealPane(target)
        revealPane(source)
        tiles=(tiles ?: Tile.Page(target)).split(target,source,vertical)
    }

    internal fun untile(id: Int) {
        val tree=tiles ?: return
        if (id !in tree.ids) return
        val remaining=tree.ids.filterNot { it==id }
        if (activeTabId==id) selectTab(remaining.first())
        tiles=tree.retain(remaining.toSet()) as? Tile.Pairing
    }

    fun closeSplit() { tiles=null }

    fun toggleSplit() {
        if (tiles!=null) closeSplit()
        else tabs.firstOrNull { it.id!=activeTabId && it.url.isNotEmpty() }?.let { openInSplit(it.id) }
    }

    /** Desktop Edit > Undo / Redo / Paste. */
    fun undo() {
        if (activeTabId != -1) engine.undo(activeTabId)
    }

    fun redo() {
        if (activeTabId != -1) engine.redo(activeTabId)
    }

    fun pasteFromClipboard(text: String) {
        if (activeTabId != -1) engine.pasteText(activeTabId, text)
    }

    /** Desktop Edit > Paste and Match Style (clipboard HTML). */
    fun pasteAndMatchStyle(html: String, plain: String) {
        if (activeTabId != -1) engine.pasteAndMatchStyle(activeTabId, html, plain)
    }

    /** Desktop View > Translation with language picker. */
    var translateLang by mutableStateOf(settings.translateTarget)
        private set

    fun updateTranslateLang(lang: String) {
        translateLang = lang
        settings.translateTarget = lang
    }

    fun translateActive(target: String = translateLang) {
        val t = activeTab ?: return
        if (t.url.isEmpty() || activeTabId == -1) return
        settings.translateTarget = target
        engine.translate(t.url, target, activeTabId)
    }

    fun openTranslate() {
        open(ChromePage.Translate)
    }

    // ---- DevTools ----

    // Keep logs, drafts and history in the current page composition, including for private tabs.
    fun devToolsEval(tabId: Int, script: String, onResult: (String) -> Unit): Boolean =
        activeTabId == tabId && engine.devToolsEval(tabId, script) {
            if (activeTabId == tabId && openPage == ChromePage.DevTools) onResult(it)
        }

    fun domSnapshot(tabId: Int, onResult: (String) -> Unit): Boolean =
        activeTabId == tabId && engine.domSnapshot(tabId) {
            if (activeTabId == tabId && openPage == ChromePage.DevTools) onResult(it)
        }

    /** Desktop user-script library. */
    val userScripts: List<String>
        get() = settings.userScriptsText.lines().filter { it.isNotBlank() }

    fun setUserScriptsText(text: String) {
        settings.userScriptsText = text
        engine.setUserScripts(text.lines())
    }

    fun injectUserScripts(): Boolean = activeTabId != -1 && engine.injectUserScripts(activeTabId)

    fun updateComicStyle(enabled: Boolean) {
        settings.comicStyle = enabled
        engine.refreshUserStyles()
    }

    fun setUserStyle(text: String, enabled: Boolean) {
        if (settings.userStyleText == text && settings.autoStyle == enabled) return
        settings.userStyleText = text
        settings.autoStyle = enabled
        engine.refreshUserStyles()
    }

    internal val loadedTabCount: Int
        get() = tabs.count { !it.sleeping && (!it.native || engine.nativeTabs[it.id]?.ready == true) }

    /** Desktop Settings > Developer. */
    fun updateRemoteDebugging(on: Boolean) {
        settings.remoteDebugging = on
        engine.setRemoteDebugging(on)
    }

    fun updateJavaScript(on: Boolean) {
        settings.javaScriptEnabled = on
        engine.setJavaScriptEnabled(on)
    }

    fun updateDomStorage(on: Boolean) {
        settings.domStorageEnabled = on
        engine.setDomStorageEnabled(on)
    }

    fun updateAcceptCookies(on: Boolean) {
        settings.acceptCookies = on
        engine.setAcceptCookies(on)
    }

    fun updateAcceptThirdPartyCookies(on: Boolean) {
        settings.acceptThirdPartyCookies = on
        engine.setAcceptThirdPartyCookies(on)
    }

    fun newPrivateTab(url: String? = null) {
        newTab(url, isPrivate = true)
    }

    /** Duplicate the active tab (desktop tab context menu). */
    internal val comparablePage get() = activeTab?.takeIf {
        org.gribble.browser.BuildConfig.HAS_RENDERER && it.url.startsWith("https://") &&
            org.gribble.browser.nativeAddress(it.url) != null
    }

    internal fun openInOtherEngine(source: GribbleEngineBox.Tab) {
        showMenu = false
        val page = comparablePage ?: return
        if (page.id != source.id || page.url != source.url || page.native != source.native) return
        newTab(page.url, page.isPrivate || privateSession, page.stackId, page.id, gribble = !page.native)
    }

    fun duplicateActiveTab() = duplicateTab(activeTabId)
    fun duplicateTab(id: Int) {
        val t = tabs.firstOrNull { it.id == id } ?: return
        if (t.native && !t.url.startsWith("https://")) return
        newTab(t.url,t.isPrivate,t.stackId,t.id,duplicate=true,gribble=t.native)
    }

    /** Open a local file/HTML document (desktop File > Open File…). */
    fun openFileHtml(html: String, fileName: String) {
        if (activeTabId == -1 || activeTab?.native == true) newTab("",isPrivate=settings.privateSession || activeTab?.isPrivate == true,gribble=false)
        val id = activeTabId
        if (id != -1) {
            engine.loadLocalHtml(html, id)
            addressFieldText = fileName
        }
        closePage()
    }

    /**
     * Create a stack. [name] null → default "Stack N". [colorIndex] null → 0
     * in the ABI (engine stores unset; the UI derives the accent from the stack
     * id the way `Design.Brand.stackColorForIdOrIndex` does).
     * Returns the new stack id (0 on failure).
     */
    fun createStack(name: String? = null, colorIndex: Int = 0): Int {
        val resolvedName = name ?: uiText("Stack %1", stacks.size + 1)
        return engine.createStack(resolvedName, colorIndex)
    }

    /** Create a stack and put [tabId] in it (tab-move → New stack). Returns the new stack id, or 0. */
    fun moveTabToNewStack(tabId: Int): Int = groupTabs(setOf(tabId))

    internal fun groupTabs(ids: Set<Int>): Int {
        if (ids.isEmpty() || !tabs.map { it.id }.containsAll(ids)) return 0
        val stack = createStack()
        if (stack == 0) return 0
        ids.forEach { engine.assignTabToStack(it,stack) }
        if (settings.autoNameStack && activeTabId in ids) tabControls.namingStack = stack
        return stack
    }

    fun renameStack(id: Int, name: String) {
        engine.renameStack(id, name)
    }

    fun setStackCollapsed(id: Int, collapsed: Boolean) {
        engine.setStackCollapsed(id, collapsed)
    }

    /** [ungroup] true keeps member tabs open unstacked; false closes them with the stack. */
    fun closeStack(id: Int, ungroup: Boolean) {
        if (ungroup) engine.closeStack(id,true)
        else tabControls.requestClose(tabsInStack(id).map { it.id }.toSet(),id)
    }

    /** [stackId] 0 removes [tabId] from its stack. */
    fun assignTabToStack(tabId: Int, stackId: Int) {
        engine.assignTabToStack(tabId, stackId)
    }

    fun newTabInStack(stackId: Int, url: String? = null) {
        newTab(url, stackId = stackId)
    }

    fun closeTab(id: Int) = tabControls.requestClose(setOf(id))

    fun closeActiveTab() {
        if (activeTabId != -1) closeTab(activeTabId)
    }

    fun dashboardStackTab(stackId: Int, privateTab: Boolean): Int? {
        val ids = tabs.filter { it.stackId == stackId && it.isPrivate == privateTab }.map { it.id }
        return tabControls.latest(ids)
    }

    fun selectTab(id: Int) {
        newTabFocus = null
        tabControls.previewing=null
        if (id != activeTabId) endFind()
        tabControls.editingAddress = null
        pickingImage = false
        picking = null
        if (tabs.none { it.id == id }) return
        if (id != activeTabId) tabControls.capture()
        tabControls.clearSelection()
        if (tiles!=null && id !in tiledIds) closeSplit()
        typedAddress=false
        searchExpanded=false
        isEditingAddress = false
        showMenu = false
        closePage()
        idleSince.remove(id)
        engine.selectTab(id)
        tabControls.used(id)
        activeTabId = id
        unread.remove(id)
        val t = tabs.firstOrNull { it.id == id }
        if (t != null) {
            addressFieldText = t.url
            isLoading = t.isLoading
            loadProgress = if (t.isLoading) 0.1 else 1.0
        }
        showTabsSheet = false
    }

    var localQuery by mutableStateOf("")
        private set

    fun submitAddress(dashboard: Boolean = false) {
        val value=addressFieldText
        addressFocus(false)
        submitQuery(value,!dashboard)
    }

    fun submitQuery(input: String,address: Boolean=false,choice: Provider?=null,literal: Boolean=false): Boolean {
        val raw=input.trim()
        if (raw.isEmpty()) return false
        if (raw.startsWith("magnet:", ignoreCase = true)) {
            offerTorrent(raw)
            return true
        }
        if (address && raw.equals("about:downloads",ignoreCase=true)) {
            open(ChromePage.Downloads)
            return true
        }
        if (address && raw.substringBefore('#').equals("about:settings",ignoreCase=true)) {
            showSettings(raw.substringAfter('#',"").lowercase())
            return true
        }
        if (address && !raw.startsWith('@')) addressFrom(raw)?.let { openUrl(it); return true }
        val privateTab=activeTab?.isPrivate ?: settings.privateSession
        val request=if (literal && choice!=null) choice.request(raw)
            else settings.engineRequest(raw,privateTab,!address,choice)
        when (request) {
            is SearchRequest.Local -> {
                open(when(request.scope) {
                    "bookmarks" -> ChromePage.Bookmarks
                    "history" -> ChromePage.History
                    else -> ChromePage.TabSearch
                })
                localQuery=request.query
                localTabMode=privateTab
            }
            is SearchRequest.Error -> {
                android.widget.Toast.makeText(getApplication<Application>(),request.message,
                    android.widget.Toast.LENGTH_SHORT).show()
                return false
            }
            is SearchRequest.Remote -> {
                val openNew = activeTabId == -1 || settings.newTabSearch
                if (!acceptsSearch(request,if (openNew) gribbleDefault else activeTab?.native == true)) return false
                if (!privateTab && settings.keepEngine) {
                    val named=if (!literal && raw.startsWith('@')) {
                        val nick=raw.takeWhile { !it.isWhitespace() }.drop(1).lowercase()
                        settings.allProviders().find { it.nickname==nick }
                    } else choice
                    if (named!=null) settings.lastEngine=named.key
                }
                if (openNew) newTab("",privateTab,source=activeTab?.id)
                closePage()
                if (!engine.load(request.address,activeTabId,request.form)) {
                    android.widget.Toast.makeText(getApplication<Application>(),
                        uiText("Could not open this HTTPS search"),android.widget.Toast.LENGTH_SHORT).show()
                    return false
                }
                addressFieldText=if (activeTab?.native == true) activeTab?.url.orEmpty() else request.address
            }
        }
        if (!address && !privateTab) retainedSearch=if (settings.retainQuery) input else ""
        searchExpanded=false
        return true
    }

    fun reload() {
        if (activeTabId != -1) engine.reload(activeTabId)
    }

    fun stop() {
        if (activeTabId != -1) engine.stop(activeTabId)
    }

    fun goBack() {
        if (activeTabId != -1) engine.back(activeTabId)
    }

    fun goForward() {
        if (activeTabId != -1) engine.forward(activeTabId)
    }

    fun goHome() {
        // Desktop "New Tab" opens the dashboard (NewTabPage / about:newtab).
        val home = settings.homepage.trim()
        when (val target = startupAddress(home)) {
            "about:blank" -> newTab(target)
            null, "about:newtab" -> newTab("")
            else -> openUrl(target)
        }
    }

    fun beginFind() = pageFind.open()
    fun endFind() = pageFind.close()

    internal fun setSiteBlocking(id: Int, host: String, enabled: Boolean) {
        val page = activeTab ?: return
        if (page.id != id || page.isPrivate || blockingSite(page.url) != host) return
        val sites = settings.exemptSites()
        settings.blockerExceptions = (if (enabled) sites-host else sites+host).joinToString("\n")
        engine.updateViews()
    }

    fun updateContentBlocking(on: Boolean) {
        contentBlocking = on
        settings.blockContent = on
        engine.setContentBlocking(on)
    }

    fun updateDesktopMode(desktop: Boolean) {
        isDesktopMode = desktop
        settings.requestDesktopSite = desktop
        engine.setDesktopMode(desktop)
    }

    var openFeedbackSettings = false
        private set
    fun showFeedbackSettings() {
        open(ChromePage.Settings)
        openFeedbackSettings = true
    }

    var openBlockingSettings = false
        private set
    fun showBlockingSettings() {
        open(ChromePage.Settings)
        openBlockingSettings = true
    }

    internal var pickingImage by mutableStateOf(false)
    internal var picking by mutableStateOf<org.gribble.browser.engine.ElementMode?>(null)

    var openBackgroundSettings = false
        private set
    fun showBackgroundSettings() {
        open(ChromePage.Settings)
        openBackgroundSettings = true
    }

    internal var torrentSource by mutableStateOf<String?>(null)
        private set

    internal fun offerTorrent(source: String) {
        if (torrentSource != null || pendingDownload != null || engine.access.pending != null) return
        if (source.startsWith("content://") || source.startsWith("magnet:", ignoreCase = true)) {
            torrentSource = source
        }
    }

    internal fun dismissTorrent() { torrentSource = null }

    internal var openDownloadSettings = false
        private set
    private var settingsSection: String? = null

    /** Only browser UI can request the privileged settings document. */
    fun showSettings(section: String = "appearance") {
        open(ChromePage.Settings)
        if (section == "downloads") {
            openDownloadSettings = true
            return
        }
        if (org.gribble.browser.BuildConfig.HAS_RENDERER) settingsSection = when (section) {
            "force-dark-controls", "dark" -> "dark"
            "mouse", "touch" -> "mouse"
            "background", "search", "tabs", "memory", "privacy", "permissions", "blocking",
            "languages", "feedback", "advanced" -> section
            else -> "appearance"
        }
    }

    internal fun takeSettingsSection() = settingsSection.also { settingsSection = null }

    var openDarkSettings = false
        private set

    fun showDarkSettings() {
        open(ChromePage.Settings)
        openDarkSettings = true
    }

    var openDashboardSettings = false
        private set
    fun editDashboard() {
        open(ChromePage.Settings)
        openDashboardSettings = true
    }

    fun open(page: ChromePage) {
        newTabFocus = null
        if (page != ChromePage.Settings) darkDrafts.clear()
        picking = null
        openDownloadSettings = false
        openDashboardSettings = false
        localTabMode=null
        localQuery = ""
        openDarkSettings = false
        openBackgroundSettings = false
        settingsSection = null
        openFeedbackSettings = false
        openBlockingSettings = false
        typedAddress=false
        searchExpanded=false
        isEditingAddress = false
        addressFieldText = activeTab?.url.orEmpty()
        if (isFinding) endFind()
        openPage = page
        showMenu = false
        showTabsSheet = false
    }

    fun closePage() {
        darkDrafts.clear()
        localTabMode=null
        localQuery = ""
        openPage = ChromePage.None
    }

    fun openUrl(url: String) {
        newTabFocus = null
        if (!url.startsWith("https://", ignoreCase = true)) return
        closePage()
        if (activeTabId != -1) {
            if (engine.load(url, activeTabId)) addressFieldText = if (activeTab?.native == true) activeTab?.url.orEmpty() else url
        } else {
            newTab(url)
        }
    }

    fun bookmarkActive() {
        val t = activeTab ?: return
        if (t.url.startsWith("https://")) library.addBookmark(t.title, t.url)
    }

    /** Desktop View > Reload Without Cache. Stub treats it as reload. */
    fun reloadBypassingCache() {
        if (activeTabId != -1) engine.reload(activeTabId)
    }

    /** Desktop File > Reopen Closed Tab — last closed URL kept in memory. */
    private data class ClosedTab(val url: String, val timeMs: Long, val gribble: Boolean)
    private val closedTabs = ArrayDeque<ClosedTab>()
    var canReopenClosedTab by mutableStateOf(false)
        private set

    fun removeHistory(url: String, wholeSite: Boolean = false) {
        val removed = HistoryRemoval(settings.publicSuffixes).apply { add(url,wholeSite) }
        library.removeHistory(removed)
        closedTabs.removeAll { removed.matches(it.url) }
        canReopenClosedTab = closedTabs.isNotEmpty()
        engine.regularNativeTabs.forEach { it.removeHistory(url,wholeSite) }
        // Edit the stored copy directly. Saving all open tabs here could undo Clear History.
        if (settings.savedSession.isEmpty()) return
        val rows = runCatching { org.json.JSONArray(settings.savedSession) }.getOrNull()
        if (rows != null) for (i in 0 until rows.length()) {
            val row = rows.optJSONObject(i) ?: continue
            val history = navigationHistory(row.optJSONArray("navigation"),row.optString("url"))
            row.remove("navigation")
            history?.excluding(removed)?.let { row.put("navigation",it) }
        }
        settings.savedSession = rows?.toString().orEmpty()
    }

    fun clearHistory(since: Long = Long.MIN_VALUE) {
        retainedSearch=""
        library.clearHistory(since)
        tabControls.clearPreviews()
        org.gribble.browser.engine.GribbleFilter.clear(since)
        engine.regularNativeTabs.forEach { it.clearLog(since); it.clearSavedHistory() }
        // Stored steps have no visit timestamps. Remove them for every range.
        if (since != Long.MIN_VALUE && settings.savedSession.isNotEmpty()) {
            val rows = runCatching { org.json.JSONArray(settings.savedSession) }.getOrNull()
            if (rows != null) for (i in 0 until rows.length()) rows.optJSONObject(i)?.remove("navigation")
            settings.savedSession = rows?.toString().orEmpty()
        }
        if (since == Long.MIN_VALUE) settings.savedSession = ""
        closedTabs.removeAll { it.timeMs >= since }
        canReopenClosedTab = closedTabs.isNotEmpty()
    }

    fun noteClosedTab(url: String, timeMs: Long = System.currentTimeMillis(), gribble: Boolean = false) {
        if (url.isNotEmpty()) {
            closedTabs.addFirst(ClosedTab(url, timeMs, gribble))
            if (closedTabs.size > 25) closedTabs.removeLast()
        }
        canReopenClosedTab = closedTabs.isNotEmpty()
    }

    fun reopenClosedTab() {
        if (settings.privateSession && closedTabs.firstOrNull()?.gribble == true) {
            android.widget.Toast.makeText(getApplication<Application>(),
                uiText("Turn off Skip history for new tabs to reopen this Gribble tab."),android.widget.Toast.LENGTH_LONG).show()
            return
        }
        val closed = closedTabs.removeFirstOrNull() ?: return
        canReopenClosedTab = closedTabs.isNotEmpty()
        newTab(closed.url,gribble=closed.gribble)
    }

    /** Desktop View > Open Next / Previous Tab. */
    fun openNextTab() = tabControls.switch(1)
    fun openPreviousTab() = tabControls.switch(-1)

    fun searchTabs() = open(ChromePage.TabSearch)

    fun setDefaultZoom(percent: Int) {
        settings.defaultZoom = percent.coerceIn(50,300).toString()
        engine.refreshTextSizes()
    }

    val pageTextSize: Int
        get() = settings.textSize(appearanceHost(activeTab?.url.orEmpty()), activeTab?.isPrivate == true)

    fun setSiteSize(host: String, privateTab: Boolean, percent: Int?) {
        settings.setTextSize(host,privateTab,percent)
        engine.refreshTextSizes()
    }

    private fun changeTextSize(percent: Int?) {
        val tab = activeTab ?: return
        val host = appearanceHost(tab.url) ?: return
        setSiteSize(host,tab.isPrivate,percent)
    }

    fun zoomIn() = changeTextSize((pageTextSize * 1.1 + 0.5).toInt())
    fun zoomOut() = changeTextSize((pageTextSize / 1.1 + 0.5).toInt())
    fun resetZoom() = changeTextSize(null)

    /** Desktop View > Force Dark Mode (page content). */
    fun updateForceDark(on: Boolean) {
        settings.darkEnabled = on
        engine.refreshAppearance()
    }

    fun selectAllInPage() {
        if (activeTabId != -1) engine.selectAll(activeTabId)
    }

    /** Desktop Edit > Copy (page text via WebView execCommand). */
    fun copyPage() {
        if (activeTabId != -1) engine.copyPageText(activeTabId)
    }

    /** Desktop File > Quit — finishes the host Activity. */
    fun quitApp() {
        quitRequested = true
    }

    var quitRequested by mutableStateOf(false)

    fun shareText(): String {
        val t = activeTab ?: return ""
        return when {
            t.title.isNotEmpty() && t.url.isNotEmpty() -> "${t.title}\n${t.url}"
            t.url.isNotEmpty() -> t.url
            else -> t.title
        }
    }

    fun moveTabToStack(tabId: Int, stackId: Int) {
        engine.assignTabToStack(tabId, stackId)
    }

    fun removeTabFromStack(tabId: Int) {
        engine.assignTabToStack(tabId, 0)
    }

    override fun onCleared() {
        endFind()
        org.gribble.browser.downloads.DownloadQueue.endPrivateSession()
        engine.close()
        super.onCleared()
    }

    companion object {
        fun addressFrom(raw: String): String? {
            val value = raw.trim()
            if (value.none { it.isWhitespace() }) {
                if (value.startsWith("https://", true)) return "https://" + value.substring(8)
                if (value.startsWith("http://", true)) return "https://" + value.substring(7)
                val host = value.substringBefore('/').substringBefore('?').substringBefore('#')
                if ("://" !in value && (host.contains('.') || host == "localhost") &&
                    '@' !in host && !host.startsWith(".")) return "https://$value"
            }
            return null
        }
    }
}
