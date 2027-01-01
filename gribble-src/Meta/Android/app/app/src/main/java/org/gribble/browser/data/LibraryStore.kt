package org.gribble.browser.data

import androidx.compose.runtime.*
import android.content.Context
import android.content.SharedPreferences
import org.json.JSONArray
import org.json.JSONObject

/**
 * App-local library stores (bookmarks, history, downloads) and user settings.
 *
 * Quiet, no missing info: persistence is SharedPreferences JSON in v1. Desktop
 * uses LibWebView stores; swapping the backing file later must not change
 * these call sites. Private-mode history is not written.
 */
data class BookmarkItem(
    val id: Long,
    val title: String,
    val url: String,
    val folder: String,
)

data class HistoryItem(
    val id: Long,
    val title: String,
    val url: String,
    val visitedAtMs: Long,
    val earlierVisits: List<Long> = emptyList(),
)

data class DownloadItem(
    val id: Long,
    val fileName: String,
    val uri: String,
    val status: String, // in_progress | done | failed
    val bytes: Long,
    val createdAtMs: Long = System.currentTimeMillis(),
)

class LibraryStore(context: Context) {
    private val prefs: SharedPreferences =
        context.applicationContext.getSharedPreferences("gribble_library", Context.MODE_PRIVATE)

    var bookmarks by mutableStateOf(loadBookmarks())
        private set
    var history by mutableStateOf(loadHistory())
        private set
    var downloads by mutableStateOf(loadDownloads())
        private set

    private var nextId: Long = prefs.getLong("nextId", 1L)

    private fun allocId(): Long {
        val id = nextId
        nextId = id + 1
        prefs.edit().putLong("nextId", nextId).apply()
        return id
    }

    private fun loadBookmarks(): List<BookmarkItem> {
        val raw = prefs.getString("bookmarks", "[]") ?: "[]"
        val arr = JSONArray(raw)
        return buildList {
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                add(
                    BookmarkItem(
                        id = o.getLong("id"),
                        title = o.getString("title"),
                        url = o.getString("url"),
                        folder = o.optString("folder", ""),
                    ),
                )
            }
        }
    }

    private fun loadHistory(): List<HistoryItem> {
        val raw = prefs.getString("history", "[]") ?: "[]"
        val arr = JSONArray(raw)
        return buildList {
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                add(
                    HistoryItem(
                        id = o.getLong("id"),
                        title = o.getString("title"),
                        url = o.getString("url"),
                        visitedAtMs = o.getLong("visitedAtMs"),
                        earlierVisits = o.optJSONArray("earlierVisits")?.let { visits ->
                            List(minOf(visits.length(), MAX_EARLIER_VISITS)) { visits.getLong(it) }
                        }.orEmpty(),
                    ),
                )
            }
        }
    }

    private fun loadDownloads(): List<DownloadItem> {
        val raw = prefs.getString("downloads", "[]") ?: "[]"
        val arr = JSONArray(raw)
        return buildList {
            for (i in 0 until arr.length()) {
                val o = arr.getJSONObject(i)
                add(
                    DownloadItem(
                        id = o.getLong("id"),
                        fileName = o.getString("fileName"),
                        uri = o.getString("uri"),
                        status = o.getString("status"),
                        bytes = o.getLong("bytes"),
                        createdAtMs = o.optLong("createdAtMs", Long.MIN_VALUE),
                    ),
                )
            }
        }
    }

    private fun persistBookmarks() {
        val arr = JSONArray()
        for (b in bookmarks) {
            arr.put(
                JSONObject()
                    .put("id", b.id)
                    .put("title", b.title)
                    .put("url", b.url)
                    .put("folder", b.folder),
            )
        }
        prefs.edit().putString("bookmarks", arr.toString()).apply()
    }

    private fun persistHistory() {
        val arr = JSONArray()
        for (h in history) {
            arr.put(
                JSONObject()
                    .put("id", h.id)
                    .put("title", h.title)
                    .put("url", h.url)
                    .put("visitedAtMs", h.visitedAtMs)
                    .put("earlierVisits", JSONArray(h.earlierVisits)),
            )
        }
        prefs.edit().putString("history", arr.toString()).apply()
    }

    private fun persistDownloads() {
        val arr = JSONArray()
        for (d in downloads) {
            arr.put(
                JSONObject()
                    .put("id", d.id)
                    .put("fileName", d.fileName)
                    .put("uri", d.uri)
                    .put("status", d.status)
                    .put("bytes", d.bytes)
                    .put("createdAtMs", d.createdAtMs),
            )
        }
        prefs.edit().putString("downloads", arr.toString()).apply()
    }

    fun addBookmark(title: String, url: String, folder: String = ""): BookmarkItem {
        if (url.isEmpty()) return BookmarkItem(-1, title, url, folder)
        val existing = bookmarks.firstOrNull { it.url == url && it.folder == folder }
        if (existing != null) return existing
        val item = BookmarkItem(allocId(), title.ifEmpty { url }, url, folder)
        bookmarks = bookmarks + item
        persistBookmarks()
        return item
    }

    fun removeBookmark(id: Long) {
        bookmarks = bookmarks.filterNot { it.id == id }
        persistBookmarks()
    }

    fun renameBookmark(id: Long, title: String) {
        bookmarks = bookmarks.map { if (it.id == id) it.copy(title = title) else it }
        persistBookmarks()
    }

    fun addHistory(title: String, url: String, atMs: Long = System.currentTimeMillis()) {
        if (url.isEmpty()) return
        // Keep the timestamps on the visible row so every history deletion removes its ranking data.
        val earlier = history.firstOrNull { it.url == url }?.let { row ->
            (listOf(row.visitedAtMs) + row.earlierVisits)
                .filter { it in (atMs - VISIT_WINDOW_MS)..atMs }.take(MAX_EARLIER_VISITS)
        }.orEmpty()
        val filtered = history.filterNot { it.url == url }
        history = (listOf(HistoryItem(allocId(), title.ifEmpty { url }, url, atMs, earlier)) + filtered).take(500)
        persistHistory()
    }

    internal fun removeHistory(removed: HistoryRemoval) {
        history = history.filterNot { removed.matches(it.url) }
        persistHistory()
    }

    fun clearHistory(since: Long = Long.MIN_VALUE) {
        history = history.filter { it.visitedAtMs < since }
        persistHistory()
    }

    fun addDownload(fileName: String, uri: String, bytes: Long = 0): DownloadItem {
        val item = DownloadItem(allocId(), fileName, uri, "done", bytes)
        downloads = listOf(item) + downloads
        persistDownloads()
        return item
    }

    fun updateDownload(id: Long, status: String, bytes: Long) {
        downloads = downloads.map {
            if (it.id == id) it.copy(status = status, bytes = bytes) else it
        }
        persistDownloads()
    }

    fun removeDownload(id: Long) {
        downloads = downloads.filterNot { it.id == id }
        persistDownloads()
    }

    fun clearDownloads(since: Long = Long.MIN_VALUE) {
        downloads = downloads.filter { it.createdAtMs < since }
        persistDownloads()
    }
}

/** User-facing settings that survive process death (desktop Settings subset). */
class UserSettings(context: Context) {
    private val prefs: SharedPreferences =
        context.applicationContext.getSharedPreferences("gribble_settings", Context.MODE_PRIVATE)

    private fun flag(key: String, default: Boolean = false) =
        object : kotlin.properties.ReadWriteProperty<Any?, Boolean> {
            var state by mutableStateOf(prefs.getBoolean(key, default))
            override fun getValue(thisRef: Any?, property: kotlin.reflect.KProperty<*>) = state
            override fun setValue(thisRef: Any?, property: kotlin.reflect.KProperty<*>, value: Boolean) {
                state = value
                prefs.edit().putBoolean(key, value).apply()
            }
        }

    private fun text(key: String, default: String) =
        object : kotlin.properties.ReadWriteProperty<Any?, String> {
            var state by mutableStateOf(prefs.getString(key, default) ?: default)
            override fun getValue(thisRef: Any?, property: kotlin.reflect.KProperty<*>) = state
            override fun setValue(thisRef: Any?, property: kotlin.reflect.KProperty<*>, value: String) {
                state = value
                prefs.edit().putString(key, value).apply()
            }
        }

    private val searchRows = context.assets.open("search.tsv").bufferedReader().useLines { lines ->
        lines.map { it.split('\t') }.toList()
    }
    val builtins = searchRows.map { (name,url,nickname,suggest,format) ->
        Provider(url,name,nickname,url,suggest=suggest,format=format)
    }
    internal val builtinIds = searchRows.associate { it[1] to it[5] }
    val providers = builtins.associate { it.name to it.url }
    var searchCatalog by text("searchCatalog","")
    var addressSuggestions by flag("addressSuggestions")
    var directSites by flag("directSites",true)
    var toolbarSearch by flag("toolbarSearch")
    var searchAsButton by flag("searchAsButton")
    var fieldSuggestions by flag("fieldSuggestions")
    var requireNickname by flag("requireNickname")
    var showNickname by flag("showNickname",true)
    var showEngineIcon by flag("showEngineIcon",true)
    var keepEngine by flag("keepEngine",true)
    var lastEngine by text("lastEngine","")
    var retainQuery by flag("retainQuery")
    var addressSearch by flag("addressSearch",true)
    var bookmarkAlias by text("bookmarkAlias","bookmarks")
    var siteDecisions by text("siteDecisions","{}")
    var blockedSensors by text("blockedSensors","")
    var historyAlias by text("historyAlias","history")
    var tabsAlias by text("tabsAlias","tabs")
    var bookmarkShortcut by flag("bookmarkShortcut",true)
    var historyShortcut by flag("historyShortcut",true)
    var tabsShortcut by flag("tabsShortcut",true)
    val localNames get() = mapOf("bookmarks" to bookmarkAlias,"history" to historyAlias,"tabs" to tabsAlias)
    val enabledScopes get() = setOfNotNull("bookmarks".takeIf { bookmarkShortcut },
        "history".takeIf { historyShortcut }, "tabs".takeIf { tabsShortcut })
    var searchEngine by text("searchEngine", providers.getValue("DuckDuckGo"))
    var defaultZoom by text("defaultZoom","100")
    internal var siteTextSizes by text("siteTextSizes","{}")
    internal var privateTextSizes by mutableStateOf(emptyMap<String,Int>())
    internal var privateBackgroundOnly by mutableStateOf(emptySet<String>())
    internal var privateDarkChoices by mutableStateOf(emptyMap<String,Boolean>())
    var customSearch by text("customSearch","")
    var imageEngine by text("imageEngine","")
    var privateSearch by text("privateSearch","")
    var searchSelectionInBackground by flag("searchSelectionInBackground")
    var newTabSearch by flag("newTabSearch")
    var searchDashboard by flag("searchDashboard")
    var startup by text("startup","dashboard")
    var newTabAddress by text("newTabAddress","")
    var startPage by text("startPage","about:newtab")
    var launchPages by text("launchPages","")
    var savedSession by text("savedSession","")
    var gribbleByDefault by flag("gribbleByDefault")
    var restoreGribble by flag("restoreGribble")
    var restoreGribbleHistory by flag("restoreGribbleHistory")
    var lazyRestore by flag("lazyRestore",true)
    var discardMinutes by text("discardMinutes","0")
    var backgroundLinks by flag("backgroundLinks")
    var commandOrder by text("commandOrder","")
    var hiddenCommands by text("hiddenCommands","")
    var videoSharpen by flag("videoSharpen", true)
    var videoBlend by flag("videoBlend")
    var displayRate by text("displayRate", "0")
    var suspendHidden by flag("suspendHidden")
    var autoplayPolicy by text("autoplayPolicy",if (prefs.getBoolean("autoplay",false)) "allow-audio-and-video" else "block-audio")
    var images by flag("images",true)
    var pinScrollbars by flag("pinScrollbars")
    var scrollbars by flag("scrollbars",true)
    var bookmarksBar by text("bookmarksBar","never")
    var showTabSearch by flag("showTabSearch")
    var showHome by flag("showHome",true)
    var showBand by flag("showBand",true)
    var showProgress by flag("showProgress",true)
    var radius by text("radius","264")
    var radialLabels by flag("radialLabels",false)
    var radialReverse by flag("radialReverse")
    val radialCommands: List<String> get() {
        val defaults = listOf("Open","Copy","Copy without tracking","Back","Reload","Bookmark","Share","New tab","Close tab","Theme","Find","Hide element","Tabs","Page tools","Library")
        return (commandOrder.split(",").filter { it in defaults } + defaults).distinct()
    }
    fun visibleCommands(available: List<String>): List<String> {
        val commands = radialCommands.filter { it in available && it !in hiddenCommands.split(",") }
        return commands.ifEmpty { listOf("New tab") }
    }
    var blockerExceptions by text("blockerExceptions","")
    var blockFonts by flag("blockFonts")
    private var embedBits by text("embedBits","0")
    var embedMask: Int
        get() = embedBits.toIntOrNull()?.takeIf { it in 0..7 } ?: 0
        set(value) { embedBits = value.toString() }
    var blockFacebook by flag("blockFacebook",prefs.getBoolean("blockSocial",false))
    var blockTwitter by flag("blockTwitter",prefs.getBoolean("blockSocial",false))
    var blockLinkedIn by flag("blockLinkedIn",prefs.getBoolean("blockSocial",false))
    internal val filterDirectory = context.applicationContext.filesDir.resolve("filters")
    private val assets = context.applicationContext.assets
    internal val publicSuffixes by lazy {
        assets.open("filter-suffixes.dat").bufferedReader().useLines { lines ->
            lines.filter { it.isNotBlank() && !it.startsWith("//") }.toSet()
        }
    }
    var dynamicRules by text("dynamicRules","")
    var subscriptions by text("subscriptions","[]")
    var automaticConnections by flag("automaticConnections",true)
    // An explicitly empty list means the user removed their last subscription.
    internal var pendingFilters by text("pendingFilters", "")
    internal val needsDefaultFilters get() = starterFilters && (pendingFilters.isNotEmpty() && pendingFilters != "[]" || !prefs.contains("subscriptions"))
    internal val filterResources by lazy { assets.open("filter-resources.json").use { it.readBytes() } }
    var autoFilters by flag("autoFilters", !prefs.contains("subscriptions") || pendingFilters.isNotEmpty())
    var filterRetryAt by text("filterRetryAt","0")
    var starterFilters by flag("starterFilters",true)
    var cosmeticFilters by flag("cosmeticFilters",true)
    var ignoreGeneric by flag("ignoreGeneric")
    var filterLog by flag("filterLog")
    var useMyFilters by flag("useMyFilters",true)
    var blockScripts by flag("blockScripts")
    var blockCspReports by flag("blockCspReports")
    var disablePrefetching by flag("disablePrefetching")
    var filterRules by text("filterRules","")
    var interfaceFont by text("interfaceFont","theme")
    var interfaceSize by text("interfaceSize","")
    var compact by flag("compact")
    var customEdges by flag("customEdges")
    var roundness by text("roundness","50")
    // Retired Ladybird keys fall back without replacing a saved custom scene.
    init {
        if (prefs.getString("colorTheme", null) in setOf("neutral", "harbor", "glacier", "lagoon", "moss", "saffron", "cherry", "blossom"))
            prefs.edit().putString("colorTheme", "open-clank").apply()
    }
    var colorTheme by text("colorTheme","open-clank")
        private set
    var reducedEmojis by flag("reducedEmojis",true)
    fun selectColorTheme(key: String) {
        if (key == "open-clank" && key != colorTheme) reducedEmojis = false
        colorTheme = key
    }
    var appearance by text("appearance", "system")
    var homepage by text("homepage", "")
    internal val websiteLanguageCatalog by lazy { context.applicationContext.assets.languageCatalog() }
    internal var websiteLanguages by text("websiteLanguages","")
    var translateTarget by text("translateTarget", "en")
    var userScriptsText by text("userScriptsText", "")
    var userStyleText by text("userStyleText", "")
    var autoStyle by flag("autoStyle")
    var blockContent by flag("blockContent", true)
    var requestDesktopSite by flag("requestDesktopSite")
    var showBookmarksOnNewTab by flag("showBookmarksOnNewTab", true)
    var tabLoadPolicy by text("tabLoadPolicy","on-open")
    var tabLoadThreshold by text("tabLoadThreshold","10")
    val effectiveTabThreshold get() = tabLoadThreshold.toIntOrNull()?.takeIf { it in 1..65535 } ?: 10
    var tabPosition by text("tabPosition","after-related")
    var duplicatePosition by text("duplicatePosition","next-to-original")
    var relatedOnClose by flag("relatedOnClose",true)
    var afterClose by text("afterClose","right-in-tab-order")
    var activeToPrevious by flag("activeToPrevious")
    var keepOpen by flag("keepOpen",true)
    var confirmTabs by flag("confirmTabs",true)
    var confirmCount by text("confirmCount","10")
    var multiSelect by flag("multiSelect",true)
    var includeActive by flag("includeActive",true)
    var closeButtons by text("closeButtons","selected-or-hover")
    var closeSide by text("closeSide","right")
    var inlineTabAddress by flag("inlineTabAddress")
    var doubleTapTab by text("doubleTapTab","rename")
    private var savedPhoneTabs by text("phoneTabs", "")
    var phoneTabs: String
        get() = savedPhoneTabs.ifEmpty { "bottom" }
        set(value) {
            savedPhoneTabs = value
            phoneToolbarLayout = "legacy"
        }
    var phoneToolbarLayout by text("phoneToolbarLayout", "legacy")
    val effectivePhoneLayout: String
        get() = when (phoneToolbarLayout) {
            "bottom-dual", "top-single", "bottom-single", "split", "top-strip", "traditional" -> phoneToolbarLayout
            else -> when (savedPhoneTabs) {
                "top" -> "legacy-top"
                "bottom" -> "legacy-bottom"
                "sheet" -> "legacy-sheet"
                else -> "bottom-dual"
            }
        }
    var phoneAction1 by text("phoneAction1", "back")
    var phoneAction2 by text("phoneAction2", "forward")
    var phoneAction3 by text("phoneAction3", "new-tab")
    var phoneAction4 by text("phoneAction4", "tabs")
    var phoneAction5 by text("phoneAction5", "menu")
    val phoneActions: List<String>
        get() = listOf(phoneAction1, phoneAction2, phoneAction3, phoneAction4, phoneAction5)

    fun setPhoneAction(index: Int, action: String) {
        val actions = phoneActions.toMutableList()
        val previousIndex = actions.indexOf(action)
        if (previousIndex >= 0)
            actions[previousIndex] = actions[index]
        actions[index] = action
        phoneAction1 = actions[0]
        phoneAction2 = actions[1]
        phoneAction3 = actions[2]
        phoneAction4 = actions[3]
        phoneAction5 = actions[4]
    }
    var wideTabs by text("railSide","bottom")
    var horizontalAlignment by text("horizontalTabAlignment","left")
    var reserveTabCloseSpace by flag("reserveTabCloseSpace")
    var limitTabWidth by flag("limitTabWidth")
    var detectTabTitles by flag("detectTabTitles",true)
    var showUnread by flag("showUnread",true)
    var unreadStyle by text("unreadStyle","dot")
    var dimSleepingTabs by flag("dimSleepingTabs",true)
    var stackPresentation by text("tabStackPresentation","accordion")
    var tabOverflow by text("tabOverflow","shrink-then-scroll")
    var activeMinimum by text("activeMinimum","60")
    var maximumTabWidth by text("maximumTabWidth","184")
    var compactTabs by flag("compactTabs")
    var hidePinnedTitles by flag("hidePinnedTitles")
    var tabAudioPolicy by text("tabAudioPolicy","play-all")
    var tabLoading by text("tabLoading","favicon-spinner")
    var showCycler by flag("showCycler",true)
    var cycleOrder by text("cycleOrder","tab-order")
    var hoverPreview by flag("showTabPreviewPopup",true)
    var previewMemory by flag("showTabMemoryUsage")
    var wheelSwitch by flag("switchTabsByScrolling")
    var albumCover by flag("albumCover")
    val cycleStyle get() = when {
        albumCover -> "album-cover"
        cyclePreview -> "thumbnails"
        else -> "list"
    }
    val keepSnapshots get() = hoverPreview || thumbnails || cyclePreview || albumCover
    var cyclePreview by flag("cyclePreview")
    var thumbnails by flag("thumbnails")
    var thumbnailHeight by text("thumbnailHeight","32")
    var inactiveDays by text("inactiveDays","30")
    var dragStacks by flag("stackingEnabled",true)
    var stackDelay by text("stackingDropDelayMs","450")
    var autoNameStack by flag("autoOpenStackEditor")
    var focusPageOnNewTab by flag("focusPageOnNewTab")
    var inheritStack by flag("inheritStack")
    var tileTitles by flag("showTitleBarOnEachTile",true)
    var dragTiles by flag("tilingEnabled")
    var verticalTiles by flag("verticalTiles")
    var dataCheck by text("dataCheck","0")
    var dataSuccess by text("dataSuccess","0")
    val canCheckDarkData get() = automaticConnections && allowDataChecks
    var allowDataChecks by flag("allowDataChecks",true)
    var darkEnabled by flag("darkEnabled")
    var websiteScheme by text("websiteScheme","system")
    var darkOptions by text("darkOptions", org.gribble.browser.engine.AppearancePolicy.defaults)
    var backgroundOnlyHosts by text("backgroundOnlyHosts", "{}")
    var darkOverrides by text("darkOverrides", "{}")
    var elementStyles by text("elementStyles","{}")
    var loadingWallpaper by flag("loadingWallpaper",true)
    var background by text("background", """{"pattern":"clanker-emoji-drift","enabled":true,"size":1.8,"intensity":0.38,"controls":{},"lowMotion":false}""")
    var newTabMode by text("newTabMode", if (newTabAddress.isBlank()) "dashboard" else "specific")
    var widgetOrder by text("widgetOrder","")
    var wideWidgets by text("wideWidgets","Notes,Weather")
    var showResources by flag("showResources")
    var showStacks by flag("showStacks")
    var showWeather by flag("showWeather")
    var weatherOptions by text("weatherOptions","{}")
    var favoriteSource by text("favoriteSource","all")
    var favoriteFolder by text("favoriteFolder","")
    var customFavorites by text("customFavorites","")
    var favoriteEntries by text("favoriteEntries","")
    var favoritesPosition by text("favoritesPosition","0")
    var wideFavorites by flag("wideFavorites",true)
    var showClock by flag("showClock", true)
    var showNotes by flag("showNotes")
    var notes by text("notes", "")
    var blockingSummary by flag("blockingSummary", true)
    var comicStyle by flag("comicStyle")
    var radialMenu by flag("radialMenu", true)
    var showFeedback by flag("showFeedback")
    internal var gribbleDns by text("gribbleDns",SYSTEM_DNS)
    internal var diskCacheMiB by text("diskCacheMiB","5120")
    var debugMenu by flag("debugMenu")
    var tabMonitor by flag("tabMonitor")
    internal var crashReviewStart by text("crashReviewStart","")
    internal val reviewSince get() = crashReviewStart.toLongOrNull() ?: 0L
    var remoteDebugging by flag("remoteDebugging")
    var javaScriptEnabled by flag("javaScriptEnabled", true)
    var domStorageEnabled by flag("domStorageEnabled", true)
    var globalPrivacyControl by flag("globalPrivacyControl")
    var acceptCookies by flag("acceptCookies", true)
    var acceptThirdPartyCookies by flag("acceptThirdPartyCookies")
    var privateSession by flag("privateSession")
    var github by flag("github")
    var youtube by flag("youtube")
    var autoScripts by flag("autoScripts")
}
