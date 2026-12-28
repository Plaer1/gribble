package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.os.Handler
import android.os.Looper
import androidx.activity.ComponentActivity
import androidx.compose.runtime.*
import androidx.lifecycle.DefaultLifecycleObserver
import androidx.lifecycle.LifecycleOwner
import org.gribble.browser.NativePageActivity
import org.gribble.browser.configureWebsiteLaunch
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.nativeWebsiteSettings
import org.gribble.browser.data.websitePreferences
import org.gribble.browser.nativeAddress
import org.gribble.browser.liveWebsiteStyle
import org.gribble.browser.websiteStyle
import org.gribble.renderercheck.LiveSurface
import org.gribble.renderercheck.RenderActivity
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

/** Owned by the tab, including while Compose displays another page. */
internal class NativeTab(val id: Int, private val settings: UserSettings, initialUrl: String?, val isPrivate: Boolean,
                         private val changed: (NativeTab, Boolean) -> Unit,
                         private val audioChanged: () -> Unit) {
    companion object {
        fun acceptsForm(form: String?) = form == null ||
            (form.length in 1..LiveSurface.MAX_FORM_BYTES && form.all { it.code in 33..126 })

        private val worker = Executors.newCachedThreadPool()
        private var cleaned = false
        // Activity recreation may overlap a still-running session. Only sweep
        // previous-process leftovers, before the first directory is allocated.
        @Synchronized private fun sweep(root: File) {
            if (cleaned) return
            NativePageActivity.clearSessions(root)
            cleaned = true
        }
        private val filters = Executors.newSingleThreadExecutor()
        fun clean(cache: File) {
            worker.execute { runCatching { sweep(cache.resolve("native-tabs")) } }
        }
    }

    var surface by mutableStateOf<LiveSurface?>(null)
        private set
    val pageBlocks = kotlinx.coroutines.flow.MutableStateFlow(0)
    var siteTheme by mutableStateOf<SiteTheme?>(null)
        private set
    var problem by mutableStateOf("")
        private set
    var blocked by mutableStateOf<Long?>(null)
        private set
    var protections by mutableIntStateOf(0)
        private set
    val log = NativeRequestLog()
    fun refreshLog() { if (!isPrivate) log.sync(surface,settings.filterLog,refresh = true) }
    fun clearLog(since: Long = Long.MIN_VALUE) {
        if (!isPrivate && settings.filterLog) log.sync(surface,true,since = since)
    }

    fun readBlockingCount() {
        val live = surface ?: return
        live.readBlockingCount { count, mask ->
            if (surface === live) {
                blocked = count
                protections = mask
            }
        }
    }
    var fixWarning by mutableStateOf(false)
        private set
    var updatingFixes by mutableStateOf(false)
        private set
    fun retrySiteFixes() { session?.updateSiteFixes() }

    var siteFixId: String? = null
        private set
    var updatingWebsitePreferences by mutableStateOf(false)
        private set
    var applyingFilters by mutableStateOf(false)
        private set
    var ready by mutableStateOf(false)
        private set
    // Null is the explicit introductory tab. An empty URL uses the dashboard.
    val dashboard = initialUrl == ""
    var url = initialUrl.orEmpty()
        private set
    var title = ""
        private set
    var loading = false
        private set
    var windowTicket by mutableIntStateOf(0)
        private set
    var back = false
        private set
    var forward = false
        private set
    var audible = false
        private set
    internal fun reportAudio(playing: Boolean) {
        if (audible == playing || closed) return
        audible = playing
        audioChanged()
    }

    var muted = false
        set(value) {
            field = value
            session?.sound?.muted = value
        }
    private var session: Session? = null
    // Never include the body in tab snapshots, saved sessions or error messages.
    private class Navigation(val address: String, val form: String?)
    private var pending = url.takeIf { it.startsWith("https://") }?.let { Navigation(it,null) }
    val deferred get() = pending != null && surface == null
    private var reporting = false
    private var historyCleared = false
    private var addresses: org.json.JSONArray? = null
    private var restorePending = false
    private val keepHistory get() = !isPrivate && !historyCleared && settings.startup=="restore" &&
        settings.restoreGribble && settings.restoreGribbleHistory

    fun syncHistory() {
        val enabled = keepHistory
        if (!enabled) {
            addresses = null
            restorePending = false
        }
        if (ready && reporting != enabled) {
            reporting = enabled
            surface?.reportAddresses(enabled)
        }
    }

    fun clearSavedHistory() {
        // The live Hub still holds the earlier steps. Never capture them again from this tab.
        removed = null
        historyCleared = true
        syncHistory()
    }

    // A later report from the live Hub can contain the deleted steps again.
    private var removed: org.gribble.browser.data.HistoryRemoval? = null

    internal fun removeHistory(url: String, wholeSite: Boolean) {
        if (historyCleared || isPrivate) return
        val exclusions = removed ?: org.gribble.browser.data.HistoryRemoval(settings.publicSuffixes)
        exclusions.add(url,wholeSite)
        removed = exclusions
        addresses = addresses?.excluding(exclusions)
    }

    fun savedHistory() = addresses?.takeIf { keepHistory && windowTicket==0 && !loading }

    fun restoreHistory(value: org.json.JSONArray?) {
        if (!keepHistory || session != null || pending == null) return
        addresses = navigationHistory(value,url)
        restorePending = addresses != null
    }
    var sleeping by mutableStateOf(false)
        private set
    private var discarding = false

    fun wake() {
        if (sleeping || discarding) surface?.wakeTab()
    }

    fun requestDiscard(stillIdle: () -> Boolean, done: (Boolean) -> Unit) {
        val live = surface
        fun eligible() = surface === live && !closed && !isPrivate && ready && hasDocument &&
            !loading && !sleeping && !audible && session?.sound?.hasPlayback != true &&
            windowTicket == 0 && pending == null &&
            !applyingFilters && !updatingWebsitePreferences && !updatingFixes && url.startsWith("https://")
        if (live == null || discarding || !eligible()) return done(false)
        discarding = true
        val started = live.requestDiscard(object : LiveSurface.Discard {
            override fun approve() = eligible() && stillIdle()
            override fun complete(released: Boolean) {
                if (surface === live) {
                    discarding = false
                    if (released) {
                        pageBlocks.value = 0
                        siteTheme = null
                        sleeping = true
                        hasDocument = false
                        changed(this@NativeTab,false)
                    }
                }
                done(released && surface === live)
            }
        })
        if (!started) {
            discarding = false
            done(false)
        }
    }

    private var hasDocument = false
    private var scriptPolicy = settings.javaScriptEnabled
    private var closed = false

    fun load(address: String, form: String? = null): Boolean {
        if (closed || !acceptsForm(form) || !address.startsWith("https://",true)) return false
        val target = nativeAddress(address) ?: return false
        // Keep the last displayed origin until the renderer reports a change.
        if (!hasDocument) {
            url = target
            title = ""
        }
        loading = session != null
        restorePending = false
        addresses = null
        pending = Navigation(target,form)
        if (ready && !applyingFilters && !updatingWebsitePreferences) surface?.let(::sendPending)
        changed(this,false)
        return true
    }

    private fun sendPending(view: LiveSurface) {
        val next = pending ?: return
        pending = null
        val saved = addresses?.takeIf { restorePending && keepHistory && next.form == null }
        restorePending = false
        if (saved != null) view.restoreAddresses(next.address,saved)
        else view.navigate(next.address,next.form)
    }

    fun attach(activity: ComponentActivity) {
        if (closed || session != null || problem.isNotEmpty()) return
        scriptPolicy = settings.javaScriptEnabled
        val next = Session(activity)
        session = next
        surface = next.view
        if (pending != null) {
            loading = true
            changed(this,false)
        }
        activity.lifecycle.addObserver(next)
        worker.execute { next.run() }
    }

    fun restart(activity: ComponentActivity) {
        if (closed) return
        val target = url
        release()
        problem = ""
        if (target.startsWith("https://")) load(target)
        attach(activity)
    }

    fun updateViews() {
        syncHistory()
        if (!isPrivate) log.sync(surface,settings.filterLog)
        session?.updateWebsitePreferences()
        updateBlocking()
    }

    fun updateBlocking() { session?.updateBlocking() }

    fun refresh() {
        if (closed) return
        if (session != null && scriptPolicy != settings.javaScriptEnabled) {
            fail(uiText("JavaScript settings changed. Restart this tab to use them."))
        } else if (ready && surface?.applyPageStyle(settings.liveWebsiteStyle(isPrivate),true) == false) {
            fail(uiText("Unable to apply the new appearance. Restart this tab."))
        } else if (ready) {
            session?.updateSiteFixes()
        }
    }

    /** Rebuild from saved styles every time, so switching back never accumulates previews. */
    fun previewElement(view: LiveSurface, address: String, rule: ElementRule?): Boolean {
        if (isPrivate || closed || !ready || loading || view !== surface || address != url) return false
        val host = elementHost(address,false) ?: return false
        val seed = settings.nativeWebsiteSettings()
        if (rule != null) {
            val draft = settings.elementDraft(host,rule,rule !in settings.rulesFor(host))
            settings.writeNativeElements(seed.getJSONObject("content"),draft)
        }
        return view.applyPageStyle(websiteStyle(seed),true)
    }

    fun stopLoading() {
        pending = null
        surface?.stopLoading()
        loading = false
        changed(this,false)
    }

    private fun report(address: String, caption: String, busy: Boolean, previous: Boolean, next: Boolean, window: Int) {
        if (!ready || (address.isBlank() && !hasDocument)) return
        hasDocument = true
        val finished = loading && !busy && window == windowTicket
        windowTicket = window
        url = address.ifBlank { "about:blank" }
        addresses = if (!busy && window==0 && keepHistory) {
            val history = navigationHistory(surface?.navigationHistory,url)
            val exclusions = removed
            if (exclusions == null) history else history?.excluding(exclusions)
        } else null
        title = caption
        loading = busy
        back = previous
        forward = next
        changed(this,finished)
    }

    private fun fail(message: String) {
        release()
        problem = message
        changed(this,false)
    }

    private fun release() {
        val previous = session
        session = null
        reporting = false
        log.release()
        pageBlocks.value = 0
        siteTheme = null
        surface = null
        sleeping = false
        discarding = false
        blocked = null
        protections = 0
        siteFixId = null
        fixWarning = false
        updatingFixes = false
        pending = null
        loading = false
        back = false
        windowTicket = 0
        forward = false
        ready = false
        applyingFilters = false
        updatingWebsitePreferences = false
        hasDocument = false
        previous?.shutdown()
        if (audible) {
            audible = false
            audioChanged()
        }
    }

    fun close() {
        closed = true
        release()
    }

    private inner class Session(val activity: ComponentActivity) : DefaultLifecycleObserver {
        @Volatile private var stopped = false
        @Volatile private var process: Process? = null
        val view = LiveSurface(activity) { address, caption, busy, previous, next, window ->
            if (session === this) report(address,caption,busy,previous,next,window)
        }

        init {
            view.onPageBlocks = java.util.function.IntConsumer { count ->
                if (session === this && !stopped && !sleeping) pageBlocks.value = count
            }
            view.onSiteTheme = java.util.function.IntConsumer { mode ->
                if (session === this && !stopped && !sleeping) siteTheme = when (mode) {
                    0 -> SiteTheme.Light
                    1 -> SiteTheme.Dark
                    else -> null
                }
            }
            view.onWake = Runnable {
                if (session === this) {
                    sleeping = false
                    loading = true
                    changed(this@NativeTab,false)
                }
            }
        }

        val sound = NativeAudio(activity) { playing ->
            if (session === this && !stopped) reportAudio(playing)
        }.also { it.muted = muted }

        override fun onStart(owner: LifecycleOwner) { sound.foreground = true }
        override fun onStop(owner: LifecycleOwner) { sound.foreground = false }

        private var profile: File? = null
        private var applied: NativeBlocking? = null

        private var requestedPreferences: String? = null

        fun updateWebsitePreferences() {
            if (profile == null || stopped) return
            val next = settings.websitePreferences().toString()
            if (next == requestedPreferences) return
            requestedPreferences = next
            updatingWebsitePreferences = true
            val sent = view.updateWebsitePreferences(next.toByteArray()) received@{ ok ->
                if (stopped || session !== this) return@received
                updatingWebsitePreferences = false
                if (!ok) {
                    fail(uiText("Gribble rejected website preferences. Check Languages and Autoplay, then restart this tab."))
                    return@received
                }
                resumeNavigation()
            }
            if (!sent) fail(uiText("Could not send website preferences to Gribble. Restart this tab."))
        }

        private fun resumeNavigation() {
            if (stopped || applied == null || applyingFilters || updatingWebsitePreferences) return
            if (!ready) {
                ready = true
                syncHistory()
                refresh()
            }
            sendPending(view)
        }

        private fun fixesUnavailable() {
            updatingFixes = false
            fixWarning = true
            if (!ready) updateBlocking()
        }

        // One staged cache per session. The next write waits until Hub has
        // consumed this file, even if the user restores mid-update.
        fun updateSiteFixes() {
            val home = profile ?: return
            if (stopped || updatingFixes || (!fixWarning && siteFixId == AppearancePolicy.currentDataId)) return
            updatingFixes = true
            filters.execute {
                if (stopped) return@execute
                val id = runCatching { AppearancePolicy.stageSiteFixes(activity,home) }.getOrNull()
                activity.runOnUiThread {
                    if (stopped || session !== this) return@runOnUiThread
                    if (id == null) fixesUnavailable()
                    else checkSiteFixes(id,true)
                }
            }
        }

        private fun checkSiteFixes(expected: String, reload: Boolean) {
            updatingFixes = true
            val sent = view.checkSiteFixes(reload) received@{ accepted ->
                if (stopped || session !== this) return@received
                updatingFixes = false
                if (accepted != expected) {
                    fixesUnavailable()
                    return@received
                }
                fixWarning = false
                siteFixId = accepted
                updateSiteFixes()
                if (!updatingFixes && !ready) updateBlocking()
            }
            if (!sent) fixesUnavailable()
        }

        fun updateBlocking() {
            val home = profile ?: return
            if (stopped || applyingFilters || (!ready && updatingFixes)) return
            val next = NativeBlocking.capture(settings)
            if (next == applied) return
            applyingFilters = true
            filters.execute {
                if (stopped) return@execute
                val staged = runCatching {
                    val config = next.stage(home)
                    config to config.toString().toByteArray()
                }.getOrNull()
                activity.runOnUiThread {
                    if (stopped || session !== this) return@runOnUiThread
                    if (staged == null) {
                        fail(uiText("Could not read the enabled filter lists. Check Content blocking and restart this tab."))
                        return@runOnUiThread
                    }
                    val sent = view.updateBlocking(staged.second) received@{ ok ->
                        if (stopped || session !== this) return@received
                        if (!ok) {
                            fail(uiText("Gribble rejected the blocking rules. Check Content blocking and restart this tab."))
                        } else {
                            applied = next
                            readBlockingCount()
                            applyingFilters = false
                            filters.execute { if (!stopped) next.prune(home,staged.first) }
                            // Merge changes made while copying lists before sending a queued URL.
                            updateBlocking()
                            resumeNavigation()
                        }
                    }
                    if (!sent) fail(uiText("Could not send the blocking rules to Gribble."))
                }
            }
        }

        override fun onDestroy(owner: LifecycleOwner) {
            if (session === this) fail(uiText("The browser window closed. Restart the tab to continue."))
        }

        fun shutdown() {
            stopped = true
            sound.stop()
            activity.lifecycle.removeObserver(this)
            view.stop()
            Handler(Looper.getMainLooper()).postDelayed({ process?.takeIf { it.isAlive }?.destroyForcibly() },2000)
        }

        fun run() {
            if (stopped) return
            var home: File? = null
            try {
                val root = activity.cacheDir.resolve("native-tabs")
                root.mkdirs()
                sweep(root)
                home = java.nio.file.Files.createTempDirectory(root.toPath(),"session-").toFile()
                val bin = File(activity.applicationInfo.nativeLibraryDir,"libladybird-hub.so")
                val launch = ProcessBuilder(bin.path,"--headless=manual","--force-cpu-painting",
                    "--window-width=400","--window-height=800","about:blank")
                launch.environment()["GRIBBLE_ANDROID_VIEWPORT"] = "1"
                if (isPrivate) {
                    launch.command().addAll(1,listOf("--new-window","--private"))
                    launch.environment()["GRIBBLE_ANDROID_PRIVATE"] = "1"
                }
                view.prepare(home)
                RenderActivity.prepareRuntime(activity,home,launch,home.resolve("hub.log")) { stopped }
                val initialFixes = AppearancePolicy.stageSiteFixes(activity,home)
                val file = home.resolve("XDG_CONFIG_HOME/Ladybird/Settings.json")
                file.parentFile!!.mkdirs()
                file.writeText(settings.nativeWebsiteSettings(isPrivate).toString())
                activity.configureWebsiteLaunch(launch,home)
                // A missing audio device must not prevent browsing.
                runCatching { sound.prepare(home) }.onFailure {
                    android.util.Log.w("NativeTab","Could not prepare audio",it)
                }
                if (stopped) return
                val hub = launch.start()
                process = hub
                if (stopped) return
                view.pump(hub) {
                    if (session === this && !stopped) {
                        profile = home
                        if (!isPrivate) log.sync(view,settings.filterLog)
                        checkSiteFixes(initialFixes,false)
                        updateWebsitePreferences()
                    }
                }
                if (stopped) hub.waitFor(2,TimeUnit.SECONDS)
            } catch (error: Exception) {
                if (!stopped) android.util.Log.e("NativeTab","Renderer failed",error)
            } finally {
                sound.stop()
                process?.takeIf { it.isAlive }?.destroyForcibly()
                // Let any in-flight list writer finish before removing its session.
                home?.let { folder -> filters.submit { runCatching { NativePageActivity.removeSession(folder) } }.get() }
                activity.runOnUiThread {
                    if (session === this && !stopped) fail(uiText("Gribble stopped rendering this tab."))
                }
            }
        }
    }
}
