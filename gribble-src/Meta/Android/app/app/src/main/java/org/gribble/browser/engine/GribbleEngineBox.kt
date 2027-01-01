package org.gribble.browser.engine

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.webkit.WebView

internal enum class SiteTheme { Dark, Light, Original }

/**
 * Kotlin façade over the browser engine. Mirrors
 * `UI/iOS/Gribble/Engine/GribbleEngineBox.swift`.
 *
 * Ordinary tabs use Android WebView. An opt-in Gribble tab uses a
 * dedicated Hub process and shares the same tab and navigation model.
 *
 * Callbacks are delivered on the main thread. Call command methods from the
 * main thread only. Destroying the box destroys engine web views.
 */
class GribbleEngineBox : AutoCloseable {

    data class Tab(
        val id: Int,
        val title: String,
        val url: String,
        val canGoBack: Boolean,
        val canGoForward: Boolean,
        val isLoading: Boolean,
        val isPrivate: Boolean,
        val stackId: Int = 0,
        val sleeping: Boolean = false,
        val native: Boolean = false,
    ) {
        val engineName get() = if (native) "Gribble" else "WebView"
    }

    data class Stack(
        val id: Int,
        val name: String,
        val colorIndex: Int,
        val collapsed: Boolean,
        val tabCount: Int,
    )

    data class HistoryState(val canGoBack: Boolean, val canGoForward: Boolean)

    var onDocumentTitleUpdate: ((Int) -> Unit)? = null
    var onTitleChanged: ((Int, String) -> Unit)? = null
    var onUrlChanged: ((Int, String) -> Unit)? = null
    var onLoadProgress: ((Int, Double) -> Unit)? = null
    var onLoadFinished: ((Int, Int) -> Unit)? = null
    var onHistoryChanged: ((Int, HistoryState) -> Unit)? = null
    var onTabsChanged: ((List<Tab>) -> Unit)? = null
    var onStacksChanged: ((List<Stack>) -> Unit)? = null
    var onPageMessage: ((Int, Int, String) -> Unit)? = null

    private val main = Handler(Looper.getMainLooper())
    private val backend = AndroidWebEngine()
    internal val audio get() = backend.audio
    internal val uploads get() = backend.uploads
    internal val blobs get() = backend.blobs
    internal val access get() = backend.access
    val isolatedSessions get() = backend.sessions.isolated
    fun clearSiteStorage() = backend.sessions.clearAll()
    fun clearCache(includeDisk: Boolean = true) = backend.clearCache(includeDisk)
    internal fun clearBrowsingData(storage: Boolean, cache: Boolean, since: Long = Long.MIN_VALUE, complete: (Int) -> Unit) {
        require(storage || cache)
        // WebView only offers all-time removal. Never widen a timed request.
        if (since == Long.MIN_VALUE) {
            if (storage) clearSiteStorage()
            if (cache) clearCache()
        } else require(since > 0)
        // Unopened and stopped tabs have no reusable profile.
        val views = nativeTabs.values.mapNotNull { it.surface }
        if (views.isEmpty()) return complete(0)
        var remaining = views.size
        var failed = 0
        fun received(ok: Boolean) {
            if (!ok) failed++
            if (--remaining == 0) complete(failed)
        }
        views.forEach { view ->
            if (!view.clearBrowsingData(storage,cache,since,::received)) received(false)
        }
    }

    internal fun handleMagnet(handler: (String) -> Unit) {
        backend.onMagnet = handler
    }

    internal fun handleDownloads(handler: (org.gribble.browser.DownloadOffer) -> Unit) {
        backend.onDownload = handler
    }
    internal fun refreshElementStyles() = backend.refreshElementStyles().also { nativeTabs.values.forEach { it.refresh() } }
    fun refreshWebsiteScheme() = backend.refreshWebsiteScheme().also { nativeTabs.values.forEach { it.refresh() } }
    fun updateViews() = backend.updateViews().also { nativeTabs.values.forEach { it.updateViews() } }
    fun bindSettings(settings: org.gribble.browser.data.UserSettings) {
        backend.siteSettings = settings
        GribbleFilter.configure(settings)
        backend.refreshTextSizes().also { nativeTabs.values.forEach { it.refresh() } }
        setContentBlocking(settings.blockContent)
        setDesktopMode(settings.requestDesktopSite)
        setRemoteDebugging(settings.remoteDebugging)
        setJavaScriptEnabled(settings.javaScriptEnabled)
        setDomStorageEnabled(settings.domStorageEnabled)
        setAcceptCookies(settings.acceptCookies)
        setAcceptThirdPartyCookies(settings.acceptThirdPartyCookies)
        setUserScripts(settings.userScriptsText.lines())
    }

    init {
        backend.onDocumentTitleUpdate = { id -> dispatch { onDocumentTitleUpdate?.invoke(id) } }
        backend.onTitleChanged = { id, t -> dispatch { onTitleChanged?.invoke(id, t) } }
        backend.onUrlChanged = { id, u -> dispatch { onUrlChanged?.invoke(id, u) } }
        backend.onLoadProgress = { id, p -> dispatch { onLoadProgress?.invoke(id, p) } }
        backend.onLoadFinished = { id, r -> dispatch { onLoadFinished?.invoke(id, r) } }
        backend.onHistoryChanged = { id, s ->
            dispatch { onHistoryChanged?.invoke(id, HistoryState(s.canGoBack, s.canGoForward)) }
        }
        backend.onPageMessage = { id, level, msg ->
            dispatch { onPageMessage?.invoke(id, level, msg) }
        }
        backend.onTabsChanged = { list ->
            val snapshot = list.map {
                Tab(
                    id = it.id,
                    title = it.title,
                    url = it.url,
                    canGoBack = it.canGoBack,
                    canGoForward = it.canGoForward,
                    isLoading = it.isLoading,
                    isPrivate = it.isPrivate,
                    stackId = it.stackId,
                    sleeping = it.sleeping,
                    native = it.native,
                )
            }
            dispatch { onTabsChanged?.invoke(snapshot) }
        }
        backend.onStacksChanged = { list ->
            val snapshot = list.map {
                Stack(
                    id = it.id,
                    name = it.name,
                    colorIndex = it.colorIndex,
                    collapsed = it.collapsed,
                    tabCount = it.tabCount,
                )
            }
            dispatch { onStacksChanged?.invoke(snapshot) }
        }
    }

    /** Unretained [WebView] for `tabId` (engine-owned). UI thread only. */
    fun webViewForTab(tabId: Int): WebView? = backend.webViewForTab(tabId)
    internal fun enablePageTools() = backend.enablePageTools()
    internal fun pageTools(tabId: Int) = backend.pageTools(tabId)
    internal fun pairingDocument(tabId: Int) = backend.pairingDocument(tabId)

    val version: String
        get() = backend.version

    val tabCount: Int
        get() = backend.tabCount

    val isContentBlockingEnabled: Boolean
        get() = backend.isContentBlockingEnabled

    internal fun loadingSince(id: Int) = backend.loadingSince[id]
    internal fun dismissWallpaper(id: Int, started: Long) {
        if (backend.loadingSince[id] == started) backend.loadingSince.remove(id)
    }
    internal fun pageBlocks(id: Int): kotlinx.coroutines.flow.StateFlow<Int>? =
        nativeTabs[id]?.pageBlocks ?: backend.pageBlocks[id]
    internal fun siteTheme(id: Int) = nativeTabs[id]?.siteTheme ?: backend.siteThemes[id]
    internal fun keptWebsiteTheme(id: Int) = siteTheme(id) == SiteTheme.Original
    internal fun backdrop(id: Int) = backend.backdrops[id]
    internal val nativeTabs get() = backend.nativeTabs
    internal val nativeTab get() = backend.nativeTab
    internal val regularNativeTabs get() = nativeTabs.values.filterNot { it.isPrivate }
    internal fun createNativeTab(target: String? = null, isPrivate: Boolean = false) =
        backend.newTab(target,isPrivate,gribble = true)
    internal fun restoreTab(url: String, gribble: Boolean, lazy: Boolean, muted: Boolean) =
        backend.newTab(url, deferred = lazy && !gribble, gribble = gribble, muted = muted)

    fun wake(id: Int) = backend.wake(id)
    internal fun residentTabCount() = backend.residentTabCount()
    fun checkBeforeDiscard(id: Int, stillIdle: () -> Boolean) = backend.checkBeforeDiscard(id,stillIdle)
    fun discard(id: Int) = backend.discard(id)
    fun newTab(url: String? = null, isPrivate: Boolean = false, deferred: Boolean = false): Boolean =
        backend.newTab(url, isPrivate, deferred)

    fun placeAfter(id: Int, anchor: Int) = backend.placeAfter(id,anchor)
    fun closeTab(id: Int): Boolean = backend.closeTab(id)

    fun selectTab(id: Int): Boolean = backend.selectTab(id)

    fun load(url: String, tabId: Int, form: String? = null): Boolean = backend.load(url, tabId, form)

    fun loadHtml(html: String, tabId: Int, baseUrl: String = "about:blank"): Boolean =
        backend.loadHtml(html, tabId, baseUrl)

    fun loadLocalHtml(html: String, tabId: Int): Boolean =
        backend.loadHtml(html, tabId, localDocument = true)

    fun reload(tabId: Int): Boolean = backend.reload(tabId)

    fun stop(tabId: Int): Boolean = backend.stop(tabId)

    fun back(tabId: Int): Boolean = backend.back(tabId)

    fun forward(tabId: Int): Boolean = backend.forward(tabId)

    fun find(query: String, tabId: Int, matchCase: Boolean = false, result: (Int, Int) -> Unit = { _, _ -> }): Boolean =
        backend.find(query, tabId, matchCase, result)

    fun findNext(tabId: Int): Boolean = backend.findNext(tabId)

    fun findPrev(tabId: Int): Boolean = backend.findPrev(tabId)

    fun findClear(tabId: Int): Boolean = backend.findClear(tabId)

    fun setContentBlocking(enabled: Boolean) = backend.setContentBlocking(enabled).also { nativeTabs.values.forEach { it.updateBlocking() } }

    fun setDesktopMode(desktop: Boolean) = backend.setDesktopMode(desktop)

    fun refreshTextSizes() = backend.refreshTextSizes().also { nativeTabs.values.forEach { it.refresh() } }

    fun refreshAppearance() = backend.refreshAppearance().also { nativeTabs.values.forEach { it.refresh() } }

    fun selectAll(tabId: Int): Boolean = backend.selectAll(tabId)

    fun copyPageText(tabId: Int): Boolean = backend.copyPageText(tabId)

    fun evaluateJavascript(tabId: Int, script: String): Boolean =
        backend.evaluateJavascript(tabId, script)

    fun undo(tabId: Int): Boolean = backend.undo(tabId)

    fun redo(tabId: Int): Boolean = backend.redo(tabId)

    fun pasteText(tabId: Int, text: String): Boolean = backend.pasteText(tabId, text)

    fun pasteAndMatchStyle(tabId: Int, html: String, plain: String): Boolean =
        backend.pasteAndMatchStyle(tabId, html, plain)

    fun consoleSnapshot(tabId: Int? = null): List<AndroidWebEngine.ConsoleEntry> = backend.consoleSnapshot(tabId)

    fun clearConsole(tabId: Int) = backend.clearConsole(tabId)

    fun devToolsEval(tabId: Int, script: String, callback: (String) -> Unit): Boolean =
        backend.devToolsEval(tabId, script, callback)

    fun domSnapshot(tabId: Int, callback: (String) -> Unit): Boolean =
        backend.domSnapshot(tabId, callback)

    fun translate(url: String, targetLang: String, tabId: Int): Boolean =
        backend.translate(url, targetLang, tabId)

    fun setUserScripts(scripts: List<String>) = backend.setUserScripts(scripts)

    fun userScripts(): List<String> = backend.userScripts()

    internal fun refreshUserStyles() = backend.refreshUserStyles()

    fun injectUserScripts(tabId: Int): Boolean = backend.injectUserScripts(tabId)

    fun setRemoteDebugging(enabled: Boolean) = backend.setRemoteDebugging(enabled)


    fun setJavaScriptEnabled(enabled: Boolean) = backend.setJavaScriptEnabled(enabled).also { nativeTabs.values.forEach { it.refresh() } }

    fun setDomStorageEnabled(enabled: Boolean) = backend.setDomStorageEnabled(enabled)

    fun setAcceptThirdPartyCookies(accept: Boolean) = backend.setAcceptThirdPartyCookies(accept)

    fun setAcceptCookies(accept: Boolean) = backend.setAcceptCookies(accept)

    fun setViewport(width: Int, height: Int, dpr: Double, tabId: Int) {
        backend.setViewport(width, height, dpr, tabId)
    }

    fun pump() = backend.pump()

    fun createStack(name: String?, colorIndex: Int): Int = backend.createStack(name, colorIndex)

    fun renameStack(id: Int, name: String): Boolean = backend.renameStack(id, name)

    fun setStackCollapsed(id: Int, collapsed: Boolean): Boolean =
        backend.setStackCollapsed(id, collapsed)

    fun closeStack(id: Int, ungroup: Boolean): Boolean = backend.closeStack(id, ungroup)

    fun assignTabToStack(tabId: Int, stackId: Int): Boolean =
        backend.assignTabToStack(tabId, stackId)

    fun newTabInStack(stackId: Int, url: String? = null): Boolean =
        backend.newTabInStack(stackId, url)

    fun listStacks(): List<Stack> =
        backend.listStacks().map {
            Stack(it.id, it.name, it.colorIndex, it.collapsed, it.tabCount)
        }

    private fun dispatch(block: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) block()
        else main.post(block)
    }

    override fun close() {
        backend.close()
    }

    companion object {
        /** Call once from Activity before creating tabs. */
        fun attach(context: Context) {
            AndroidWebEngine.attach(context)
        }
    }
}
