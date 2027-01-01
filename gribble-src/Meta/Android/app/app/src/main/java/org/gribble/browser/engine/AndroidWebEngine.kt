package org.gribble.browser.engine

import org.gribble.browser.uiText
import org.gribble.browser.pairing.tabs.PageTools

import org.gribble.browser.data.appearanceHost
import org.gribble.browser.data.websiteScene
import org.gribble.browser.data.textSize
import org.gribble.browser.data.forgetPrivateAppearance
import android.annotation.SuppressLint
import kotlinx.coroutines.launch
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlin.coroutines.resume
import kotlinx.coroutines.cancel
import org.json.JSONObject
import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import android.webkit.WebChromeClient
import android.webkit.PermissionRequest
import android.webkit.GeolocationPermissions
import android.webkit.WebResourceRequest
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import java.util.concurrent.ConcurrentHashMap

/**
 * Owns the main-thread tab model, WebViews and the optional Gribble renderer session.
 */
class AndroidWebEngine : AutoCloseable {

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
    )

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
    var onMagnet: ((String) -> Unit)? = null
    var onPageMessage: ((Int, Int, String) -> Unit)? = null

    internal var onDownload: ((org.gribble.browser.DownloadOffer) -> Unit)? = null
    private val main = Handler(Looper.getMainLooper())
    private val privacySignals = mutableMapOf<WebView,PrivacySignal>()
    private val mediaPoliciesByView = mutableMapOf<WebView,MediaPolicy>()
    private val webViews = ConcurrentHashMap<Int, WebView>()
    private val titles = ConcurrentHashMap<Int, String>()
    private val tabOrder = mutableListOf<Int>()
    private val urls = ConcurrentHashMap<Int, String>()
    private val loading = ConcurrentHashMap<Int, Boolean>()
    private val stackOf = ConcurrentHashMap<Int, Int>()
    private val stacks = LinkedHashMap<Int, StackMeta>()
    private val privateTabs = ConcurrentHashMap<Int, Boolean>()
    private var nextTabId = 1
    private var nextStackId = 1
    internal val uploads = FileUploads()
    internal val access = SiteAccess()
    internal val sessions = SessionStorage()
    private var selectedTabId = -1
    internal val audio = TabAudio(webViews,{ selectedTabId },{ siteSettings?.tabAudioPolicy ?: "play-all" },{ pages })
    private var desktopMode = false
    private var js = true
    private var storage = true
    private var thirdParty = false
    private val failed = mutableSetOf<Int>()
    internal fun residentTabCount() = webViews.keys.count { it !in failed } +
        pages.values.count { !it.deferred && !it.sleeping && (it.ready || it.loading) && it.problem.isNullOrEmpty() }
    @Volatile private var contentBlocking = true
    private val paintScope = kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.SupervisorJob() + kotlinx.coroutines.Dispatchers.Main.immediate)
    internal val blobs = BlobDownloads(paintScope)
    private val painting = mutableMapOf<Int, kotlinx.coroutines.Job>()
    private class DetectorSignal {
        val message = "gribble-theme-" + java.util.UUID.randomUUID()
        val wake = CompletableDeferred<Unit>()
    }
    private val detectorSignals = mutableMapOf<Int, DetectorSignal>()
    internal data class WebsiteBackdrop(val json: String, val dark: Boolean)
    internal val backdrops = androidx.compose.runtime.mutableStateMapOf<Int,WebsiteBackdrop>()

    private val requests = mutableMapOf<WebView,PageRequests>()
    // Progress can reach 100 before commit. A pending main-frame request
    // must invalidate handles even when the URL doesn't change.
    private val finishedRequests = mutableMapOf<WebView, PageRequests.Document>()
    private val syntheticViews = mutableSetOf<WebView>()

    private var pairingEnabled = false
    private val pageTools = mutableMapOf<WebView, PageTools>()

    internal fun enablePageTools() {
        ensureMain()
        if (pairingEnabled || !PageTools.supported()) return
        pairingEnabled = true
        webViews.forEach { (id, view) ->
            if (privateTabs[id] == false && view !in syntheticViews)
                PageTools.install(view)?.let { pageTools[view] = it }
        }
    }

    internal fun pageTools(id: Int): PageTools? {
        val view = webViews[id] ?: return null
        return pageTools[view]?.takeIf { pairingDocument(id) != null && it.ready(view) }
    }

    internal fun pairingDocument(id: Int): PageRequests.Document? {
        ensureMain()
        val view = webViews[id] ?: return null
        if (privateTabs[id] != false || id in localDocuments || id in failed || loading[id] == true ||
            view in syntheticViews || view.url != urls[id]) return null
        return finishedRequests[view]?.takeIf { it === requests[view]?.current && it.address == view.url }
    }
    internal val pageBlocks = androidx.compose.runtime.mutableStateMapOf<Int,MutableStateFlow<Int>>()
    internal val siteThemes = androidx.compose.runtime.mutableStateMapOf<Int,SiteTheme>()

    private fun setBackdrop(id: Int, view: WebView, scene: WebsiteBackdrop?) {
        if (scene == null) {
            if (backdrops.remove(id) != null) view.setBackgroundColor(android.graphics.Color.WHITE)
        } else {
            backdrops[id] = scene
            view.setBackgroundColor(android.graphics.Color.TRANSPARENT)
        }
    }

    private val painted = mutableSetOf<Int>()
    // Only Open File can mark an opaque document. Ordinary blank tabs stay protected.
    private val localDocuments = mutableSetOf<Int>()
    private var closed = false

    private data class StackMeta(
        var name: String,
        var colorIndex: Int,
        var collapsed: Boolean,
        val tabIds: MutableSet<Int> = mutableSetOf(),
    )

    val version: String
        get() = uiText("Android System WebView ") + WebView.getCurrentWebViewPackage()?.versionName.orEmpty()

    val tabCount: Int
        get() = urls.size

    val isContentBlockingEnabled: Boolean
        get() = contentBlocking

    fun webViewForTab(tabId: Int): WebView? = webViews[tabId]

    private val pages = androidx.compose.runtime.mutableStateMapOf<Int,NativeTab>()
    internal val nativeTabs: Map<Int,NativeTab> get() = pages
    internal val nativeTab get() = pages[selectedTabId]

    internal val loadingSince = androidx.compose.runtime.mutableStateMapOf<Int,Long>()

    private fun nativeChanged(tab: NativeTab, finished: Boolean) {
        if (closed || pages[tab.id] !== tab) return
        val old = urls.put(tab.id,tab.url)
        titles[tab.id] = tab.title.ifBlank { tab.url.ifBlank { uiText("Gribble tab") } }
        if (!tab.loading) loadingSince.remove(tab.id)
        else if (loading[tab.id] != true) loadingSince[tab.id] = android.os.SystemClock.elapsedRealtime()
        loading[tab.id] = tab.loading
        emitTabs()
        if (old != tab.url) onUrlChanged?.invoke(tab.id,tab.url)
        onLoadProgress?.invoke(tab.id,if (tab.loading) 0.15 else 1.0)
        if (finished && tab.url.startsWith("https://")) onLoadFinished?.invoke(tab.id,0)
    }

    fun newTab(url: String? = null, isPrivate: Boolean = false, deferred: Boolean = false, gribble: Boolean = false, muted: Boolean = false): Boolean {
        ensureMain()
        if (closed) return false
        if (gribble && (siteSettings == null ||
                !org.gribble.browser.BuildConfig.HAS_RENDERER)) return false
        val initial = if (gribble && !url.isNullOrEmpty() && url != "about:blank") {
            if (!url.startsWith("https://",true)) return false
            org.gribble.browser.nativeAddress(url) ?: return false
        } else url
        val id = nextTabId++
        if (gribble) pages[id] = NativeTab(id,requireNotNull(siteSettings),initial,isPrivate,::nativeChanged) { audio.refresh() }
        tabOrder.add(id)
        privateTabs[id] = isPrivate
        titles[id] = if (gribble) uiText("Gribble tab") else ""
        urls[id] = initial.orEmpty()
        loading[id] = false
        stackOf[id] = 0
        if (selectedTabId == -1) selectedTabId = id
        if (muted) audio.setMuted(id, true)
        if (!deferred) wake(id)
        emitTabs()
        return true
    }

    fun wake(id: Int) {
        pages[id]?.let { it.wake(); return }
        val url = urls[id] ?: return
        if (webViews.containsKey(id)) return
        val view = createWebView(id, privateTabs[id] == true)
        webViews[id] = view
        audio.refresh()
        applyTextSize(id,view)
        applyMedia(view,url)
        if (url.isNotEmpty()) privacySignals.getOrPut(view) { PrivacySignal() }.navigate(view,url)
    }

    private val discardChecks = java.util.WeakHashMap<WebView,Any>()

    fun checkBeforeDiscard(id: Int, stillIdle: () -> Boolean) {
        val view = webViews[id] ?: return
        if (id == selectedTabId || loading[id] == true || privateTabs[id] == true ||
            view.parent != null || !view.settings.javaScriptEnabled || !urls[id].orEmpty().startsWith("https://")) return
        if (audio.hasPlayback(id)) return
        val ticket = Any()
        discardChecks[view] = ticket
        val url = view.url
        view.evaluateJavascript(CAN_UNLOAD) { result ->
            if (discardChecks[view] !== ticket) return@evaluateJavascript
            discardChecks.remove(view)
            if (result == "true" && !closed && webViews[id] === view && view.url == url && !audio.hasPlayback(id) && stillIdle())
                discard(id)
        }
    }

    fun discard(id: Int): Boolean {
        if (id == selectedTabId || loading[id] == true || privateTabs[id] == true ||
            !urls[id].orEmpty().startsWith("https://")) return false
        val view = webViews[id] ?: return false
        if (view.parent != null) return false
        webViews.remove(id)
        audio.resetPlayback(id)
        pageBlocks.remove(id)
        cosmetics.remove(id)
        painting.remove(id)?.cancel()
        siteThemes.remove(id)
        painted.remove(id)
        backdrops.remove(id)
        loadingSince.remove(id)
        destroyWebView(view)
        audio.refresh()
        emitTabs()
        return true
    }

    fun newTabInStack(stackId: Int, url: String? = null): Boolean {
        if (stackId != 0 && !stacks.containsKey(stackId)) return false
        val ok = newTab(url)
        if (!ok) return false
        val id = nextTabId - 1
        assignTabToStack(id, stackId)
        return true
    }

    fun closeTab(id: Int): Boolean {
        ensureMain()
        if (!urls.containsKey(id)) return false
        clearConsole(id)
        pages.remove(id)?.close()
        audio.forget(id)
        pageBlocks.remove(id)
        val view = webViews.remove(id)
        stackOf.remove(id)?.let { sid -> stacks[sid]?.tabIds?.remove(id) }
        titles.remove(id)
        urls.remove(id)
        localDocuments.remove(id)
        tabOrder.remove(id)
        loading.remove(id)
        cosmetics.remove(id)
        painting.remove(id)?.cancel()
        siteThemes.remove(id)
        painted.remove(id)
        backdrops.remove(id)
        loadingSince.remove(id)
        failed.remove(id)
        val wasPrivate=privateTabs.remove(id)==true
        view?.let(::destroyWebView)
        if (wasPrivate && true !in privateTabs.values) {
            siteSettings?.forgetPrivateAppearance()
            sessions.end()
        }
        if (selectedTabId == id) {
            selectedTabId = tabOrder.firstOrNull() ?: -1
            wake(selectedTabId)
        }
        audio.refresh()
        emitTabs()
        emitStacks()
        return true
    }

    fun placeAfter(id: Int, anchor: Int) {
        ensureMain()
        if (anchor == id || anchor !in tabOrder || !tabOrder.remove(id)) return
        tabOrder.add(tabOrder.indexOf(anchor)+1,id)
        emitTabs()
    }

    fun selectTab(id: Int): Boolean {
        if (!urls.containsKey(id)) return false
        wake(id)
        if (selectedTabId != id) {
            blobs.cancel()
            uploads.cancel()
            access.cancel()
        }
        selectedTabId = id
        audio.refresh()
        emitTabs()
        return true
    }

    fun load(url: String, tabId: Int, form: String? = null): Boolean {
        pages[tabId]?.let { return it.load(url,form) }
        if (!url.startsWith("https://", ignoreCase = true)) return false
        val view = webViews[tabId] ?: return false
        ensureMain()
        uploads.cancel(view)
        painting.remove(tabId)?.cancel()
        siteThemes.remove(tabId)
        loadingSince[tabId] = android.os.SystemClock.elapsedRealtime()
        loading[tabId] = true
        localDocuments.remove(tabId)
        urls[tabId] = url
        applyTextSize(tabId,view)
        applyMedia(view,url)
        finishedRequests.remove(view)
        if (form == null) privacySignals.getOrPut(view) { PrivacySignal() }.navigate(view,url) else view.postUrl(url,form.toByteArray())
        emitTabs()
        return true
    }

    /** Load raw HTML (desktop File > Open File… for local documents). */
    fun loadHtml(html: String, tabId: Int, baseUrl: String = "about:blank", localDocument: Boolean = false): Boolean {
        val view = webViews[tabId] ?: return false
        ensureMain()
        uploads.cancel(view)
        loading[tabId] = true
        painting.remove(tabId)?.cancel()
        siteThemes.remove(tabId)
        if (localDocument && baseUrl == "about:blank") localDocuments.add(tabId)
        else localDocuments.remove(tabId)
        urls[tabId] = baseUrl
        applyTextSize(tabId,view)
        applyMedia(view,baseUrl)
        // A local file can use an HTTPS base. History can return to it.
        syntheticViews.add(view)
        finishedRequests.remove(view)
        requests.getValue(view).prepare(baseUrl)
        view.loadDataWithBaseURL(baseUrl, html, "text/html", "utf-8", null)
        emitTabs()
        return true
    }

    fun reload(tabId: Int): Boolean {
        pages[tabId]?.let { if (it.ready) it.surface?.reload() else return it.load(it.url); return true }
        val view = webViews[tabId] ?: return false
        ensureMain()
        uploads.cancel(view)
        applyMedia(view,view.url)
        finishedRequests.remove(view)
        view.reload()
        return true
    }

    fun stop(tabId: Int): Boolean {
        pages[tabId]?.let { it.stopLoading(); return true }
        val view = webViews[tabId] ?: return false
        ensureMain()
        finishedRequests.remove(view)
        view.stopLoading()
        loadingSince.remove(tabId)
        loading[tabId] = false
        emitTabs()
        return true
    }

    fun back(tabId: Int): Boolean {
        pages[tabId]?.let { it.surface?.back(); return it.ready }
        val view = webViews[tabId] ?: return false
        if (!view.canGoBack()) return false
        ensureMain()
        uploads.cancel(view)
        applyMedia(view,view.copyBackForwardList().let { it.getItemAtIndex(it.currentIndex-1)?.url })
        finishedRequests.remove(view)
        view.goBack()
        return true
    }

    fun forward(tabId: Int): Boolean {
        pages[tabId]?.let { it.surface?.forward(); return it.ready }
        val view = webViews[tabId] ?: return false
        if (!view.canGoForward()) return false
        ensureMain()
        uploads.cancel(view)
        applyMedia(view,view.copyBackForwardList().let { it.getItemAtIndex(it.currentIndex+1)?.url })
        finishedRequests.remove(view)
        view.goForward()
        return true
    }

    /** Android WebView find (AsyncQuery). v1 starts the find; no match-count callback. */
    fun find(query: String, tabId: Int, matchCase: Boolean, result: (Int, Int) -> Unit): Boolean {
        ensureMain()
        pages[tabId]?.let { page ->
            return page.ready && page.surface?.findText(query, matchCase, result) == true
        }
        val view = webViews[tabId] ?: return false
        view.setFindListener { index, count, done ->
            if (done && webViews[tabId] === view) result(index, count)
        }
        view.findAllAsync(query)
        return true
    }

    fun findNext(tabId: Int): Boolean {
        pages[tabId]?.let { return it.surface?.moveMatch(true) == true }
        val view = webViews[tabId] ?: return false
        ensureMain()
        view.findNext(true)
        return true
    }

    fun findPrev(tabId: Int): Boolean {
        pages[tabId]?.let { return it.surface?.moveMatch(false) == true }
        val view = webViews[tabId] ?: return false
        ensureMain()
        view.findNext(false)
        return true
    }

    fun findClear(tabId: Int): Boolean {
        pages[tabId]?.let { it.surface?.endFind(); return true }
        val view = webViews[tabId] ?: return false
        ensureMain()
        view.setFindListener(null)
        view.clearMatches()
        return true
    }

    fun setContentBlocking(enabled: Boolean) {
        contentBlocking = enabled
        refreshCosmetics()
    }

    fun setDesktopMode(desktop: Boolean) {
        desktopMode = desktop
        for ((_, view) in webViews) {
            applyUserAgent(view)
        }
    }

    fun refreshTextSizes() = webViews.forEach { (id, view) -> applyTextSize(id,view) }

    private fun applyTextSize(id: Int,view: WebView) {
        val prefs = siteSettings ?: return
        val target = prefs.textSize(appearanceHost(urls[id].orEmpty()),privateTabs[id]==true)
        if (view.settings.textZoom != target) view.settings.textZoom = target
    }

    private val cosmetics = mutableMapOf<Int,CosmeticSession>()
    private fun refreshCosmetics() = webViews.forEach { (id,view) -> applyCosmetics(id,view) }

    private fun applyCosmetics(id: Int,view: WebView) {
        cosmetics.remove(id)
        val prefs = siteSettings ?: return
        val url = urls[id] ?: return
        if (!js || id in failed || !url.startsWith("https://")) return
        val enabled = contentBlocking && prefs.cosmeticFilters &&
            !GribbleFilter.exempt(android.net.Uri.parse(url).host?.lowercase().orEmpty()) &&
            (prefs.starterFilters || prefs.subscriptions != "[]" || prefs.useMyFilters && prefs.filterRules.isNotBlank())
        if (!enabled) {
            CosmeticSession.clear(view,url)
            return
        }
        val session = CosmeticSession(view,url,prefs.ignoreGeneric,paintScope) {
            cosmetics[id] === it && webViews[id] === view && urls[id] == url && js && id !in failed
        }
        cosmetics[id] = session
        session.start()
    }

    fun refreshElementStyles() = webViews.forEach { (id,view) -> applyElementStyles(id,view) }

    private fun applyElementStyles(id: Int,view: WebView) {
        val url = urls[id] ?: return
        if (!js || id in failed) return
        val host = elementHost(url,privateTabs[id] != false) ?: return
        val prefs = siteSettings ?: return
        ElementStyles.apply(view,url,prefs.rulesFor(host))
    }

    fun refreshAppearance() = webViews.forEach { (id, view) -> applyAppearance(id, view) }

    private fun applyAppearance(id: Int, view: WebView, early: Boolean = false) {
        painting.remove(id)?.cancel()
        siteThemes.remove(id)
        val url = urls[id] ?: return
        val prefs = siteSettings ?: return
        val local = id in localDocuments && url == "about:blank"
        if (!js || id in failed || (!local && !url.startsWith("https://")) || url.length > 8192) return
        val selection = SceneAssets.read(view.context, "selection-accent.js")
        view.evaluateJavascript("($selection)(${prefs.colorTheme == "open-clank"})", null)
        // This placeholder goes only to the desktop evaluator. WebView never sees a file URL.
        val policyUrl = if (local) "file:///document.html" else url
        val privateTab = privateTabs[id]==true
        if (!prefs.darkEnabled && prefs.darkOverrides == "{}" && (!privateTab || prefs.privateDarkChoices.isEmpty()) && id !in painted &&
            !JSONObject(prefs.darkOptions).getJSONObject("automation").getBoolean("enabled")) return
        painting[id] = paintScope.launch {
            val script = try {
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Default) {
                    val policy = AppearancePolicy.evaluate(view.context, prefs, policyUrl, privateTab)
                    val theme = policy.getJSONObject("theme")
                    val enabled = policy.getBoolean("enabled")
                    val only = policy.optString("engine") == "backgroundOnly"
                    val dark = only || theme.getInt("mode") == 1
                    val backdrop = if (enabled) {
                        websiteScene(prefs.background)?.takeIf {
                            only || theme.optBoolean("useBrowserBackground") || it.optString("pattern") == "clanker-emoji-drift"
                        }?.let { scene ->
                            if (scene.optString("baseColor").isBlank())
                                scene.put("baseColor",theme.getString(if (dark) "darkSchemeBackgroundColor" else "lightSchemeBackgroundColor"))
                            WebsiteBackdrop(scene.toString(),dark)
                        }
                    } else null
                    val runtime = if (enabled) SceneAssets.read(view.context, "paint.js") else ""
                    val font = if (enabled && !only && theme.optBoolean("useFont") && theme.optString("fontFamily") == "Comic Clank")
                        comicFont else ""
                    """(() => {
                        if(location.href !== ${JSONObject.quote(url)} || !document.documentElement) return;
                        if ($early && (!document.body || ${policy.optBoolean("shouldDetectDarkTheme")})) return;
                        if(!globalThis.gribblePaint) { $runtime }
                        $font
                        globalThis.gribblePaint?.($policy,${backdrop != null});
                        if (!$enabled) return;
                        if ($only) return "background";
                        if (globalThis.gribblePaint?.detectedDark) return "native";
                        if (!document.documentElement.dataset.gribbleEngine) return;
                        return (globalThis.gribblePaint.retryHint ? "pending-" : "") + ($dark ? "dark" : "light");
                    })();""" to backdrop
                }
            } catch (cancelled: kotlinx.coroutines.CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                appendConsole(id, 2, error.message ?: uiText("Appearance error"))
                return@launch
            }
            if (js && webViews[id] === view && urls[id] == url && (!local || id in localDocuments)) {
                painted.add(id)
                val ticket = coroutineContext[kotlinx.coroutines.Job]
                fun current() = painting[id] === ticket && js && webViews[id] === view &&
                    urls[id] == url && id !in failed && (!local || id in localDocuments)
                suspend fun evaluate(code: String) = suspendCancellableCoroutine<String?> { result ->
                    view.evaluateJavascript(code) { result.resume(it) }
                }
                val applied = evaluate(script.first)
                if (!current()) return@launch
                val result = when (applied) {
                    "\"native\"", "\"background\"" -> SiteTheme.Original
                    "\"dark\"", "\"pending-dark\"" -> SiteTheme.Dark
                    "\"light\"", "\"pending-light\"" -> SiteTheme.Light
                    else -> null
                }
                if (result != null) siteThemes[id] = result
                val pending = applied == "\"pending-dark\"" || applied == "\"pending-light\""
                setBackdrop(id,view,script.second.takeIf { result == SiteTheme.Dark || result == SiteTheme.Light || applied == "\"background\"" })
                if (!pending) return@launch

                // Only the current top-level document can confirm a theme change.
                // A console notification alone carries no decision or page data.
                val signal = DetectorSignal()
                detectorSignals[id] = signal
                val guard = "location.href === ${JSONObject.quote(url)}"
                try {
                    if (evaluate("$guard && globalThis.gribblePaint?.retryHint?.('${signal.message}')") != "true") return@launch
                    signal.wake.await()
                    if (!current()) return@launch
                    val detected = evaluate("$guard && globalThis.gribblePaint?.detectedDark === true && !document.documentElement.dataset.gribbleEngine")
                    if (current() && detected == "true") {
                        siteThemes[id] = SiteTheme.Original
                        setBackdrop(id,view,null)
                    }
                } finally {
                    if (detectorSignals[id] === signal) detectorSignals.remove(id)
                }
            }
        }
    }

    fun selectAll(tabId: Int): Boolean {
        val view = webViews[tabId] ?: return false
        ensureMain()
        view.evaluateJavascript("document.execCommand('selectAll', false, null);", null)
        return true
    }

    fun copyPageText(tabId: Int): Boolean {
        val view = webViews[tabId] ?: return false
        ensureMain()
        view.evaluateJavascript(
            "(function(){var t=document.body&&document.body.innerText?document.body.innerText:'';" +
                "var ta=document.createElement('textarea');ta.value=t;document.body.appendChild(ta);ta.select();" +
                "try{document.execCommand('copy');}catch(e){}document.body.removeChild(ta);return t.length;})();",
            null,
        )
        return true
    }

    fun evaluateJavascript(tabId: Int, script: String): Boolean {
        val view = webViews[tabId] ?: return false
        ensureMain()
        view.evaluateJavascript(script, null)
        return true
    }

    // ---- desktop Edit / Translation / User scripts / DevTools ----

    fun undo(tabId: Int): Boolean =
        evaluateJavascript(tabId, "document.execCommand('undo', false, null);")

    fun redo(tabId: Int): Boolean =
        evaluateJavascript(tabId, "document.execCommand('redo', false, null);")

    /**
     * Desktop Edit > Paste (plain text). Uses the Android clipboard into the
     * focused field; rich paste-and-match-style is not available in WebView.
     */
    fun pasteText(tabId: Int, text: String): Boolean {
        if (text.isEmpty()) return false
        val escaped = text
            .replace("\\", "\\\\")
            .replace("'", "\\'")
            .replace("\n", "\\n")
            .replace("\r", "")
        return evaluateJavascript(
            tabId,
            "(function(){var a=document.activeElement;" +
                "if(a&&(a.tagName==='INPUT'||a.tagName==='TEXTAREA')){" +
                "var s=a.selectionStart||0,e=a.selectionEnd||0;" +
                "a.value=a.value.slice(0,s)+'$escaped'+a.value.slice(e);" +
                "a.selectionStart=a.selectionEnd=s+'$escaped'.length;}" +
                "else{document.execCommand('insertText',false,'$escaped');}})();",
        )
    }

    /**
     * Desktop Edit > Paste and Match Style. Inserts the clipboard HTML into a
     * contentEditable host so the browser applies the target's computed styles,
     * then reads the resulting plain text back into the focused field / range.
     * Falls back to [pasteText] when HTML is unavailable.
     */
    fun pasteAndMatchStyle(tabId: Int, html: String, plain: String) = pasteText(tabId, plain)

    fun translate(url: String, targetLang: String, tabId: Int): Boolean {
        val encodedUrl = java.net.URLEncoder.encode(url, "UTF-8")
        val translateUrl =
            "https://translate.google.com/translate?sl=auto&tl=$targetLang&u=$encodedUrl"
        return load(translateUrl, tabId)
    }

    // ---- DevTools (desktop Inspect / Debug console) ----

    data class ConsoleEntry(val tabId: Int, val level: Int, val message: String)

    private val consoleLogs = mutableListOf<ConsoleEntry>()

    fun consoleSnapshot(tabId: Int?): List<ConsoleEntry> = consoleLogs.filter { it.tabId == (tabId ?: selectedTabId) }

    fun clearConsole(id: Int) {
        consoleLogs.removeAll { it.tabId == id }
    }

    private fun appendConsole(id: Int, level: Int, message: String) {
        if (consoleLogs.size >= 500) consoleLogs.removeAt(0)
        consoleLogs.add(ConsoleEntry(id, level, message))
    }

    fun devToolsEval(tabId: Int, script: String, callback: (String) -> Unit): Boolean {
        ensureMain()
        val view = webViews[tabId] ?: return false
        if (!view.settings.javaScriptEnabled) return false
        val document = requests[view]?.current ?: return false
        view.evaluateJavascript(script) { result ->
            // Even reloading the same URL replaces the original document.
            if (webViews[tabId] === view && requests[view]?.current === document)
                callback(result ?: "null")
        }
        return true
    }

    fun domSnapshot(tabId: Int, callback: (String) -> Unit): Boolean {
        // Bound transfer into the browser process. One extra code unit signals truncation.
        return devToolsEval(tabId, "document.documentElement?.outerHTML.slice(0, ${SNAPSHOT_LIMIT + 1})", callback)
    }

    /** Desktop user-script library: JS injected into every finished page. */
    private val embeddedFont by lazy {
        val font = checkNotNull(appContext).assets.open("ComicClank-Medium.woff2").use {
            android.util.Base64.encodeToString(it.readBytes(), android.util.Base64.NO_WRAP)
        }
        font
    }
    private val comicFont by lazy {
        "if(!window.__gribbleFont){window.__gribbleFont=new FontFace('Comic Clank',Uint8Array.from(atob('$embeddedFont'), c => c.charCodeAt(0)), {weight:'500'});document.fonts.add(window.__gribbleFont);}"
    }
    private val comicStyle by lazy { readAsset("comic-clankify-everything.user.css") }
    private val github by lazy { readAsset("github-repository-file-list.user.js") }
    private val youtube by lazy { readAsset("youtube-windowed-fullscreen.user.js") }
    private fun readAsset(name: String) = checkNotNull(appContext).assets.open(name).bufferedReader().use { it.readText() }
    var siteSettings: org.gribble.browser.data.UserSettings? = null

    private fun scriptUrl(id: Int, view: WebView): String? {
        if (!js || !view.settings.javaScriptEnabled || webViews[id] !== view || id in failed || loading[id] == true)
            return null
        // WebView.url can still be about:blank in onPageFinished. Use the
        // completed navigation and enforce the exact URL again in the document.
        return urls[id]?.takeIf { it.startsWith("https://") }
    }

    // A syntax error can invalidate a whole evaluation before a try/catch runs.
    // Compile each source independently and recheck the document on every call.
    private fun evaluateSource(view: WebView, url: String, source: String, once: String? = null) {
        if (source.isBlank()) return
        val guard = if (once == null) "" else "if (window.$once) return; window.$once = true;"
        view.evaluateJavascript("""
            (() => {
                if (location.href !== new URL(${JSONObject.quote(url)}).href) return;
                $guard
                try {
                    $source
                } catch (_) { console.warn("Gribble script failed"); }
            })();
        """.trimIndent(), null)
    }

    private fun applyScripts(id: Int, view: WebView) {
        val url = scriptUrl(id,view) ?: return
        val prefs = siteSettings ?: return
        val uri = android.net.Uri.parse(url)
        when {
            prefs.github && uri.host == "github.com" && uri.pathSegments.size >= 2 ->
                evaluateSource(view,url,github,"__gribbleGithub")
            prefs.youtube && uri.host in listOf("youtube.com", "www.youtube.com") ->
                evaluateSource(view,url,youtube,"__gribbleYoutube")
        }
        applyUserStyles(view,url,refresh = false)
        if (prefs.autoScripts) evaluateSource(view,url,prefs.userScriptsText,"__gribbleUserScript")
    }

    fun refreshUserStyles() {
        webViews.forEach { (id, view) -> scriptUrl(id,view)?.let { applyUserStyles(view,it,refresh = true) } }
    }

    private fun applyUserStyles(view: WebView, url: String, refresh: Boolean) {
        val prefs = siteSettings ?: return
        fun sheet(id: String, css: String, font: String = "") {
            if (!refresh && css.isBlank()) return
            // Keep a handle to our own sheet. Never remove a site's node by ID.
            evaluateSource(view,url,"""
                const key = "$id";
                const previous = window.__gribbleUserSheets ??= new Map();
                const old = previous.get(key);
                if (old) {
                    old.node.remove();
                    if (old.sheet) document.adoptedStyleSheets = document.adoptedStyleSheets.filter(s => s !== old.sheet);
                    previous.delete(key);
                }
                const text = ${JSONObject.quote(css)};
                if (!text.trim()) return;
                $font
                const node = document.createElement("style");
                node.id = key;
                node.textContent = text;
                (document.head || document.documentElement).append(node);
                let sheet;
                if (!node.sheet && typeof CSSStyleSheet.prototype.replaceSync === "function") {
                    sheet = new CSSStyleSheet();
                    sheet.replaceSync(text);
                    document.adoptedStyleSheets = [...document.adoptedStyleSheets, sheet];
                }
                previous.set(key, {node, sheet});
            """.trimIndent())
        }
        sheet("gribble-comic", if (prefs.comicStyle) comicStyle else "",
            if (prefs.comicStyle) comicFont else "")
        sheet("gribble-user-css", if (prefs.autoStyle) prefs.userStyleText else "")
    }

    private val userScripts = mutableListOf<String>()

    fun setUserScripts(scripts: List<String>) {
        userScripts.clear()
        userScripts.addAll(scripts)
    }

    fun userScripts(): List<String> = userScripts.toList()

    fun injectUserScripts(tabId: Int): Boolean {
        ensureMain()
        val view = webViews[tabId] ?: return false
        val url = scriptUrl(tabId,view) ?: return false
        val payload = userScripts.joinToString("\n")
        if (payload.isBlank()) return false
        evaluateSource(view,url,payload)
        return true
    }

    /** Desktop Settings > Developer: enable remote debugging (chrome://inspect). */
    fun setRemoteDebugging(enabled: Boolean) {
        WebView.setWebContentsDebuggingEnabled(enabled)
    }

    fun setJavaScriptEnabled(enabled: Boolean) {
        js = enabled
        for ((id, view) in webViews) {
            if (!enabled) {
                if (cosmetics.remove(id) != null) CosmeticSession.clear(view,urls[id].orEmpty())
                painting.remove(id)?.cancel()
                siteThemes.remove(id)
                // The open document retains its transparent theme CSS until the next load.
                backdrops[id]?.let { scene ->
                    val solid = JSONObject(scene.json).put("enabled",false)
                    backdrops[id] = scene.copy(json = solid.toString())
                }
            }
            view.settings.javaScriptEnabled = enabled
            if (enabled) audio.checkPlayback(id) else audio.resetPlayback(id)
        }
        if (enabled) {
            refreshCosmetics()
            refreshElementStyles()
            refreshAppearance()
        }
        audio.refresh()
    }

    fun setDomStorageEnabled(enabled: Boolean) {
        storage = enabled
        for ((_, view) in webViews) {
            view.settings.domStorageEnabled = enabled
        }
    }

    fun setAcceptThirdPartyCookies(accept: Boolean) {
        thirdParty = accept
        webViews.forEach { (id,view) -> sessions.setThirdParty(view,privateTabs[id]==true,accept) }
    }

    fun clearCache(includeDisk: Boolean = true) {
        val profiles = webViews.entries.groupBy { privateTabs[it.key] == true }
        profiles.values.forEach { it.first().value.clearCache(includeDisk) }
        // The regular profile outlives its last WebView, even in a Gribble-only window.
        if (includeDisk && false !in profiles) {
            val temporary = WebView(checkNotNull(appContext))
            try {
                temporary.clearCache(true)
            } finally {
                temporary.destroy()
            }
        }
    }

    fun setAcceptCookies(accept: Boolean) {
        sessions.setCookies(accept)
    }

    fun setViewport(width: Int, height: Int, dpr: Double, tabId: Int) {
        // WebView sizes itself; CSS zoom can come later. Recorded only.
    }

    fun pump() = Unit

    // ---- stacks ----

    fun createStack(name: String?, colorIndex: Int): Int {
        val id = nextStackId++
        val idx = when {
            colorIndex in 1..5 -> colorIndex
            colorIndex < 0 -> 0
            else -> ((colorIndex - 1) % 5) + 1
        }
        stacks[id] = StackMeta(name.orEmpty(), idx, collapsed = false)
        emitStacks()
        return id
    }

    fun renameStack(id: Int, name: String): Boolean {
        val s = stacks[id] ?: return false
        s.name = name
        emitStacks()
        return true
    }

    fun setStackCollapsed(id: Int, collapsed: Boolean): Boolean {
        val s = stacks[id] ?: return false
        s.collapsed = collapsed
        emitStacks()
        return true
    }

    fun closeStack(id: Int, ungroup: Boolean): Boolean {
        val s = stacks.remove(id) ?: return false
        for (tabId in s.tabIds.toList()) {
            if (ungroup) {
                stackOf[tabId] = 0
            } else {
                closeTab(tabId)
            }
        }
        emitTabs()
        emitStacks()
        return true
    }

    fun assignTabToStack(tabId: Int, stackId: Int): Boolean {
        if (!urls.containsKey(tabId)) return false
        if (stackId != 0 && !stacks.containsKey(stackId)) return false
        stacks.values.forEach { it.tabIds.remove(tabId) }
        stackOf[tabId] = stackId
        if (stackId != 0) stacks[stackId]?.tabIds?.add(tabId)
        emitTabs()
        emitStacks()
        return true
    }

    fun listStacks(): List<Stack> = stackSnapshot()

    // ---- web view factory ----

    @SuppressLint("SetJavaScriptEnabled")
    private fun createWebView(tabId: Int, isPrivate: Boolean): WebView {
        val context = appContext ?: error("AndroidWebEngine.attach(context) required")
        val view = WebView(WebsiteContext(context,siteSettings?.websiteScheme ?: "system"))
        sessions.configure(view,isPrivate,thirdParty)
        view.settings.javaScriptEnabled = js
        view.settings.allowFileAccess = false
        view.settings.allowContentAccess = false
        view.settings.domStorageEnabled = storage
        view.settings.loadWithOverviewMode = true
        view.settings.useWideViewPort = true
        view.settings.builtInZoomControls = true
        view.settings.displayZoomControls = false
        if (isPrivate) {
            view.settings.cacheMode = WebSettings.LOAD_NO_CACHE
        }
        applyUserAgent(view)
        applyViewPreferences(view)
        view.setDownloadListener { url, agent, disposition, mime, _ ->
            if (url.startsWith("https://") && webViews[tabId] === view && selectedTabId == tabId && access.foreground()) {
                val name = downloadName(android.webkit.URLUtil.guessFileName(url, disposition, mime))
                val source = android.net.Uri.parse(view.url.orEmpty())
                val target = android.net.Uri.parse(url)
                val sameOrigin = source.scheme == "https" && source.host != null && source.host == target.host &&
                    source.port == target.port
                val cookie = if (sameOrigin) sessions.downloadCookie(url, isPrivate) else null
                onDownload?.invoke(org.gribble.browser.DownloadOffer(url,
                    if (mime == "application/x-bittorrent" && !name.endsWith(".torrent",true)) "$name.torrent" else name,
                    isPrivate,cookie,agent))
            }
        }
        // Progress can reach 100 before the document finish callback.
        var pendingDocument: String? = null
        var finishedDocument = false
        val tracker = PageRequests()
        requests[view] = tracker
        blobs.install(view, tracker, isPrivate, { access.foreground() && access.pending == null }) {
            webViews[tabId] === view && selectedTabId == tabId && !closed
        }
        view.webViewClient = object : WebViewClient() {

            override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): android.webkit.WebResourceResponse? {
                if (request.isForMainFrame) {
                    if (request.url.scheme == "https") tracker.intercept(request.url.toString())
                    return null
                }
                if (!contentBlocking) return null
                val document = tracker.current
                return GribbleFilter.intercept(request,document.address,isPrivate)?.also {
                    document.blocks.update { it + 1 }
                }
            }

            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
                if (request.url.scheme.equals("magnet", true)) {
                    if (request.isForMainFrame && request.hasGesture() && !request.isRedirect &&
                        webViews[tabId] === view && selectedTabId == tabId && !closed &&
                        access.foreground() && access.pending == null
                    ) onMagnet?.invoke(request.url.toString())
                    return true
                }
                if (request.url.scheme != "https") return true
                if (request.isForMainFrame) applyMedia(view,request.url.toString())
                return false
            }

            override fun onPageStarted(view: WebView, url: String, favicon: Bitmap?) {
                if (webViews[tabId] !== view) return
                finishedRequests.remove(view)
                pageTools[view]?.invalidate()
                blobs.cancel(view)
                uploads.cancel(view)
                val document = tracker.started(url) ?: return
                pageBlocks[tabId] = document.blocks
                if (url != "about:blank") localDocuments.remove(tabId)
                discardChecks.remove(view)
                finishedDocument = false
                pendingDocument = url
                applyMedia(view,url)
                audio.resetPlayback(tabId)
                access.cancel(view)
                cosmetics.remove(tabId)
                painting.remove(tabId)?.cancel()
                siteThemes.remove(tabId)
                painted.remove(tabId)
                setBackdrop(tabId,view,null)
                failed.remove(tabId)
                loading[tabId] = true
                urls[tabId] = url
                applyTextSize(tabId,view)
                onLoadProgress?.invoke(tabId, 0.1)
                onUrlChanged?.invoke(tabId, url)
                emitTabs()
            }

            override fun onPageCommitVisible(view: WebView, url: String) {
                if (webViews[tabId] === view && pendingDocument != null && urls[tabId] == url && view.url == url) {
                    loadingSince.remove(tabId)
                    applyAppearance(tabId,view,early = true)
                }
            }

            override fun doUpdateVisitedHistory(view: WebView, url: String, isReload: Boolean) {
                // History API changes can occur without another document load.
                if (webViews[tabId] !== view || url == urls[tabId] || view.url != url ||
                    !url.startsWith("https://") || tabId in failed) return
                val wasFinished = finishedRequests.remove(view) === tracker.current
                tracker.history(url)
                if (wasFinished && !isReload) finishedRequests[view] = tracker.current
                urls[tabId] = url
                onUrlChanged?.invoke(tabId,url)
                emitTabs()
                onHistoryChanged?.invoke(tabId,HistoryState(view.canGoBack(),view.canGoForward()))
                applyAppearance(tabId,view,early = pendingDocument != null)
                applyCosmetics(tabId,view)
                applyElementStyles(tabId,view)
            }

            override fun onPageFinished(view: WebView, url: String) {
                if (webViews[tabId] !== view || pendingDocument == null) return
                // A page may have replaced its own URL before a slow resource finishes.
                val current = view.url?.takeIf { it.startsWith("https://") } ?: url
                if (current != url && (url != pendingDocument || current != urls[tabId])) return
                audio.checkPlayback(tabId)
                tracker.finished()
                pendingDocument = null
                loadingSince.remove(tabId)
                finishedDocument = tabId !in failed
                if (finishedDocument && !isPrivate && tracker.current.address == current)
                    finishedRequests[view] = tracker.current
                loading[tabId] = false
                urls[tabId] = current
                applyTextSize(tabId,view)
                titles[tabId] = view.title.orEmpty()
                onLoadProgress?.invoke(tabId, 1.0)
                emitTabs()
                if (tabId !in failed) onLoadFinished?.invoke(tabId, 0)
                onTitleChanged?.invoke(tabId, titles[tabId].orEmpty())
                onUrlChanged?.invoke(tabId, current)
                onHistoryChanged?.invoke(
                    tabId,
                    HistoryState(view.canGoBack(), view.canGoForward()),
                )
                applyCosmetics(tabId,view)
                applyElementStyles(tabId,view)
                applyAppearance(tabId, view)
                applyScripts(tabId, view)
                emitTabs()
            }

            override fun onReceivedError(
                view: WebView,
                request: WebResourceRequest,
                error: android.webkit.WebResourceError,
            ) {
                if (request.isForMainFrame) {
                    pendingDocument = null
                    loadingSince.remove(tabId)
                    loading[tabId] = false
                    cosmetics.remove(tabId)
                    siteThemes.remove(tabId)
                    failed.add(tabId)
                    painting.remove(tabId)?.cancel()
                    setBackdrop(tabId,view,null)
                    onLoadFinished?.invoke(tabId, 2)
                    emitTabs()
                }
            }
        }
        audio.install(view)
        view.webChromeClient = object : WebChromeClient() {
            override fun onShowFileChooser(view: WebView, callback: android.webkit.ValueCallback<Array<android.net.Uri>>, params: FileChooserParams): Boolean =
                selectedTabId == tabId && webViews[tabId] === view && access.foreground() && uploads.show(view, callback, params)


            override fun onPermissionRequest(request: PermissionRequest) {
                val resources = request.resources
                val sensors = resources.map {
                    when (it) {
                        PermissionRequest.RESOURCE_VIDEO_CAPTURE -> Sensor.Camera
                        PermissionRequest.RESOURCE_AUDIO_CAPTURE -> Sensor.Microphone
                        else -> return request.deny()
                    }
                }.toSet()
                access.request(view,request,request.origin.toString(),sensors,isPrivate,{ selectedTabId == tabId }) {
                    if (it) request.grant(resources) else request.deny()
                }
            }

            override fun onPermissionRequestCanceled(request: PermissionRequest) = access.withdrawn(view,request)

            override fun onGeolocationPermissionsShowPrompt(origin: String, callback: GeolocationPermissions.Callback) {
                access.request(view,null,origin,setOf(Sensor.Location),isPrivate,{ selectedTabId == tabId }) {
                    callback.invoke(origin,it,false)
                }
            }

            override fun onGeolocationPermissionsHidePrompt() = access.withdrawn(view,null)

            override fun onProgressChanged(view: WebView, newProgress: Int) {
                if (webViews[tabId] !== view) return
                // A stalled connection can hold back onPageStarted until the response arrives.
                if (newProgress < 100 && loading[tabId] != true)
                    loadingSince[tabId] = android.os.SystemClock.elapsedRealtime()
                if (newProgress == 100) loadingSince.remove(tabId)
                loading[tabId] = newProgress < 100
                onLoadProgress?.invoke(tabId, newProgress / 100.0)
            }

            override fun onReceivedTitle(view: WebView, title: String?) {
                if (webViews[tabId] !== view) return
                val previous = titles[tabId].orEmpty()
                if (finishedDocument && loading[tabId] != true && previous.isNotEmpty() && previous != title.orEmpty())
                    onDocumentTitleUpdate?.invoke(tabId)
                titles[tabId] = title.orEmpty()
                onTitleChanged?.invoke(tabId, title.orEmpty())
                emitTabs()
            }

            override fun onConsoleMessage(consoleMessage: android.webkit.ConsoleMessage?): Boolean {
                val msg = consoleMessage?.message() ?: return super.onConsoleMessage(consoleMessage)
                if (webViews[tabId] !== view) return true
                if (audio.receive(tabId,msg)) return true
                detectorSignals[tabId]?.takeIf { it.message == msg }?.let { it.wake.complete(Unit); return true }
                if (cosmetics[tabId]?.receive(msg) == true) return true
                val level = when (consoleMessage.messageLevel()) {
                    android.webkit.ConsoleMessage.MessageLevel.ERROR -> 2
                    android.webkit.ConsoleMessage.MessageLevel.WARNING -> 1
                    else -> 0
                }
                appendConsole(tabId, level, msg)
                onPageMessage?.invoke(tabId, 1, msg)
                return true
            }
        }
        if (!isPrivate && pairingEnabled) PageTools.install(view)?.let { pageTools[view] = it }
        return view
    }

    private fun applyMedia(view: WebView,url: String?) {
        val prefs=siteSettings ?: return
        view.settings.mediaPlaybackRequiresUserGesture = prefs.mediaPolicy(url)!=PLAY
    }

    private fun applyViewPreferences(view: WebView) {
        val prefs = siteSettings ?: return
        (view.context as? WebsiteContext)?.applyScheme(view,prefs.websiteScheme)
        privacySignals.getOrPut(view) { PrivacySignal() }.configure(view, prefs.globalPrivacyControl, prefs.websiteLanguages)
        mediaPoliciesByView.getOrPut(view) { MediaPolicy() }.configure(view,prefs)
        applyMedia(view,view.url)
        view.settings.loadsImagesAutomatically = prefs.images
        val showBars = prefs.pinScrollbars || prefs.scrollbars
        view.isVerticalScrollBarEnabled = showBars
        view.isHorizontalScrollBarEnabled = showBars
        view.isScrollbarFadingEnabled = !prefs.pinScrollbars
        view.invalidate()
    }

    fun refreshWebsiteScheme() {
        val scheme = siteSettings?.websiteScheme ?: return
        webViews.values.forEach { (it.context as? WebsiteContext)?.applyScheme(it,scheme) }
    }

    fun updateViews() {
        siteSettings?.let(GribbleFilter::configure)
        refreshCosmetics()
        webViews.forEach { (_,view) ->
            applyViewPreferences(view)
            if (siteSettings?.suspendHidden == true && !view.isAttachedToWindow) view.onPause() else view.onResume()
        }
    }

    private fun applyUserAgent(view: WebView) {
        val native = WebSettings.getDefaultUserAgent(view.context)
        view.settings.userAgentString = if (desktopMode) {
            // Track the installed WebView without exposing its full build number.
            val major = CHROME_MAJOR.find(native)?.groupValues?.get(1) ?: "159"
            "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/$major.0.0.0 Safari/537.36"
        } else native
    }

    private fun destroyWebView(view: WebView) {
        blobs.cancel(view)
        uploads.cancel(view)
        view.setFindListener(null)
        requests.remove(view)
        finishedRequests.remove(view)
        syntheticViews.remove(view)
        pageTools.remove(view)?.invalidate()
        privacySignals.remove(view)
        mediaPoliciesByView.remove(view)
        access.cancel(view)
        runCatching {
            view.webViewClient = WebViewClient()
            view.stopLoading()
            view.webChromeClient = null
            (view.parent as? android.view.ViewGroup)?.removeView(view)
            view.destroy()
        }
    }

    private fun tabSnapshot(): List<Tab> {
        val ids = tabOrder.toList()
        return ids.map { id ->
            val view = webViews[id]
            val page = pages[id]
            Tab(
                id = id,
                title = titles[id].orEmpty().ifEmpty { view?.title.orEmpty() },
                url = urls[id].orEmpty().ifEmpty { view?.url.orEmpty() },
                canGoBack = page?.back ?: (view?.canGoBack() == true),
                canGoForward = page?.forward ?: (view?.canGoForward() == true),
                isLoading = loading[id] == true,
                isPrivate = privateTabs[id] == true,
                stackId = stackOf[id] ?: 0,
                sleeping = view == null && (page == null || page.deferred || page.sleeping),
                native = page != null,
            )
        }
    }

    private fun stackSnapshot(): List<Stack> =
        stacks.map { (id, meta) ->
            Stack(
                id = id,
                name = meta.name,
                colorIndex = if (meta.colorIndex == 0) ((id - 1) % 5) + 1 else meta.colorIndex,
                collapsed = meta.collapsed,
                tabCount = meta.tabIds.size,
            )
        }

    private fun emitTabs() {
        val snapshot = tabSnapshot()
        dispatch { onTabsChanged?.invoke(snapshot) }
    }

    private fun emitStacks() {
        val snapshot = stackSnapshot()
        dispatch { onStacksChanged?.invoke(snapshot) }
    }

    private fun dispatch(block: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) block()
        else main.post(block)
    }

    private fun ensureMain() {
        check(Looper.myLooper() == Looper.getMainLooper()) {
            "AndroidWebEngine commands must run on the main thread"
        }
    }

    override fun close() {
        ensureMain()
        consoleLogs.clear()
        cosmetics.clear()
        paintScope.cancel()
        backdrops.clear()
        siteThemes.clear()
        pageBlocks.clear()
        loadingSince.clear()
        pages.values.toList().forEach { it.close() }
        pages.clear()
        closed = true
        audio.stop()
        webViews.values.forEach(::destroyWebView)
        webViews.clear()
        siteSettings?.forgetPrivateAppearance()
        sessions.end()
    }

    companion object {
        const val SNAPSHOT_LIMIT = 64 * 1024
        private val CHROME_MAJOR = Regex("Chrome/([0-9]+)[.]")

        @Volatile
        private var appContext: android.content.Context? = null

        /** Call from Application/Activity before creating tabs. */
        fun attach(context: android.content.Context) {
            appContext = context.applicationContext
            SessionStorage.cleanPreviousSessions()
        }
    }
}
