package org.gribble.browser

import android.content.Intent
import android.os.Bundle
import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.Surface
import androidx.compose.ui.Modifier
import androidx.activity.viewModels
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.repeatOnLifecycle
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import org.gribble.browser.pairing.alarms.PairingAlarms
import org.gribble.browser.engine.observeSchedule
import org.gribble.browser.engine.scheduleFields
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.AdaptiveBrowserRoot
import java.net.URI
import java.net.URISyntaxException

// Validate external input before handing either launch path to the browser.
// Upgrade the scheme and HTTP default port so encoded path, query, and fragment bytes survive.
internal fun incomingWebLink(raw: String?): String? {
    if (raw == null) return null
    val uri = try {
        URI(raw)
    } catch (_: URISyntaxException) {
        return null
    }
    if (uri.host.isNullOrBlank() || uri.rawUserInfo != null || uri.port !in -1..65535 || uri.port == 0)
        return null
    return when {
        uri.scheme.equals("https", ignoreCase = true) -> raw
        uri.scheme.equals("http", ignoreCase = true) -> {
            val authority = uri.rawAuthority ?: return null
            val hostAndPort = if (uri.port == 80) authority.substringBeforeLast(':') else authority
            "https://$hostAndPort" + raw.removePrefix("${uri.scheme}://$authority")
        }
        else -> null
    }
}

class MainActivity : ComponentActivity() {

    private val model by viewModels<BrowserModel>()
    private val filePicker = registerForActivityResult(androidx.activity.result.contract.ActivityResultContracts.StartActivityForResult()) {
        model.engine.uploads.result(it)
    }
    internal val pairingAlarms by lazy { PairingAlarms(this) }

    private fun acceptLink(intent: Intent) {
        if (intent.action == "org.gribble.browser.DOWNLOADS") {
            model.open(org.gribble.browser.model.ChromePage.Downloads)
            return
        }
        if (intent.action != Intent.ACTION_VIEW) return
        val uri = intent.data ?: return
        when {
            uri.scheme.equals("magnet", true) -> model.offerTorrent(uri.toString())
            uri.scheme == "content" && !uri.authority.isNullOrBlank() &&
                intent.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION != 0 &&
                checkUriPermission(uri, android.os.Process.myPid(), android.os.Process.myUid(),
                    Intent.FLAG_GRANT_READ_URI_PERMISSION) == android.content.pm.PackageManager.PERMISSION_GRANTED -> {
                // Some document providers let Android resolve the MIME type from the granted URI.
                lifecycleScope.launch {
                    val type = intent.type ?: kotlinx.coroutines.withContext(Dispatchers.IO) {
                        runCatching { contentResolver.getType(uri) }.getOrNull()
                    }
                    if (type.equals("application/x-bittorrent",true)) model.offerTorrent(uri.toString())
                }
            }
            else -> model.newTab(incomingWebLink(intent.dataString) ?: return)
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        acceptLink(intent)
    }

    override fun onStart() {
        super.onStart()
        org.gribble.browser.downloads.DownloadQueue.get(this).refresh()
        model.engine.uploads.launch = { filePicker.launch(it) }
        model.engine.access.foreground = {
            model.openPage == org.gribble.browser.model.ChromePage.None &&
                model.tabControls.cycle.isEmpty() && model.tabControls.pending == null && model.tabControls.previewing == null && !model.showTabsSheet && !model.showMenu && model.pendingDownload == null && model.torrentSource == null &&
                lifecycle.currentState.isAtLeast(androidx.lifecycle.Lifecycle.State.STARTED)
        }
    }

    private fun handleTabKey(event: KeyEvent): Boolean {
        if (model.tabControls.previewing!=null) return false
        if (model.openPage == org.gribble.browser.model.ChromePage.None && !model.showTabsSheet &&
            !model.showMenu && model.tabControls.pending == null && model.engine.access.pending == null &&
            model.pendingDownload == null && model.torrentSource == null && model.pageFind.available) {
            val open = event.isCtrlPressed && event.keyCode == KeyEvent.KEYCODE_F
            val advance = event.keyCode == KeyEvent.KEYCODE_F3 || (event.isCtrlPressed && event.keyCode == KeyEvent.KEYCODE_G)
            if (open || advance || (model.isFinding && event.keyCode == KeyEvent.KEYCODE_ESCAPE)) {
                if (event.action == KeyEvent.ACTION_DOWN) {
                    if (event.keyCode == KeyEvent.KEYCODE_ESCAPE) model.endFind()
                    else if (advance && model.isFinding) model.pageFind.move(!event.isShiftPressed)
                    else model.beginFind()
                }
                return true
            }
        }
        val tabs = model.tabControls
        if (tabs.keyboard && event.keyCode == KeyEvent.KEYCODE_ESCAPE) {
            tabs.end()
            return true
        }
        if (tabs.keyboard && event.action == KeyEvent.ACTION_UP &&
            event.keyCode in listOf(KeyEvent.KEYCODE_CTRL_LEFT,KeyEvent.KEYCODE_CTRL_RIGHT)) {
            tabs.end(tabs.highlight)
            return true
        }
        if (event.isCtrlPressed && event.keyCode == KeyEvent.KEYCODE_TAB && tabs.pending == null &&
            model.engine.access.pending == null && model.pendingDownload == null && model.torrentSource == null) {
            if (event.action == KeyEvent.ACTION_DOWN) tabs.begin(true,if (event.isShiftPressed) -1 else 1)
            return true
        }
        return false
    }

    override fun onStop() {
        model.newTabFocus = null
        model.tabControls.previewing=null
        model.tabControls.end()
        model.engine.uploads.launch = null
        model.engine.access.foreground = { false }
        model.engine.access.cancel()
        model.saveSession()
        super.onStop()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        NativePageActivity.cleanAbandonedProfiles(cacheDir)
        org.gribble.browser.engine.NativeTab.clean(cacheDir)
        enableEdgeToEdge()
        val original = window.callback
        window.callback = object : android.view.Window.Callback by original {
            override fun dispatchKeyEvent(event: KeyEvent): Boolean =
                handleTabKey(event) || original.dispatchKeyEvent(event)
        }
        org.gribble.browser.engine.GribbleEngineBox.attach(this)
        lifecycleScope.launch {
            lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
                kotlinx.coroutines.withContext(Dispatchers.IO) { pairingAlarms.reconcile() }
            }
        }
        if (savedInstanceState == null) acceptLink(intent)
        setContent {
            val browserModel = model
            val prefs = model.settings
            androidx.compose.runtime.LaunchedEffect(prefs.displayRate) {
                val rate = prefs.displayRate.toIntOrNull()?.takeIf { it in 1..240 } ?: 0
                window.attributes = window.attributes.apply { preferredRefreshRate = rate.toFloat() }
            }
            androidx.compose.runtime.LaunchedEffect(prefs.autoFilters, prefs.automaticConnections, prefs.blockContent, prefs.starterFilters) {
                lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
                    while (true) {
                        model.filterLists.checkForUpdates()
                        kotlinx.coroutines.delay(15 * 60_000L)
                    }
                }
            }
            androidx.compose.runtime.LaunchedEffect(prefs.colorTheme) {
                model.engine.refreshAppearance()
            }
            val schedule = androidx.compose.runtime.remember(prefs.darkOptions) { org.json.JSONObject(prefs.darkOptions) }
            val intervalDays = schedule.getJSONObject("updates").getInt("intervalDays")
            androidx.compose.runtime.LaunchedEffect(prefs.allowDataChecks, prefs.automaticConnections, intervalDays) {
                if (!prefs.canCheckDarkData) {
                    model.compatibility.automatic(intervalDays) // Stop any in-flight automatic download.
                    return@LaunchedEffect
                }
                lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
                    while (true) {
                        model.compatibility.automatic(intervalDays)
                        kotlinx.coroutines.delay(60_000L)
                    }
                }
            }
            androidx.compose.runtime.LaunchedEffect(prefs.discardMinutes) {
                val minutes = prefs.discardMinutes.toInt()
                if (minutes > 0) while (true) {
                    model.discardInactive(minutes)
                    kotlinx.coroutines.delay(30000L)
                }
            }
            val night = androidx.compose.foundation.isSystemInDarkTheme()
            androidx.compose.runtime.LaunchedEffect(night) {
                if (prefs.websiteScheme == "system") model.engine.refreshWebsiteScheme()
            }
            val clockFields = androidx.compose.runtime.remember(schedule) { scheduleFields(schedule).toString() }
            androidx.compose.runtime.LaunchedEffect(clockFields, night) {
                val fields = org.json.JSONObject(clockFields)
                lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
                    observeSchedule(this@MainActivity,fields) { active ->
                        if (model.scheduleActive != active) {
                            model.scheduleActive = active
                            model.engine.refreshAppearance()
                        }
                    }
                }
            }
            Design.GribbleTheme(prefs, darkTheme = model.scheduleActive.takeIf { schedule.getBoolean("changeBrowserTheme") } ?: when (model.settings.appearance) {
                "dark" -> true
                "light" -> false
                else -> androidx.compose.foundation.isSystemInDarkTheme()
            }) {
                val dark = Design.chrome().isDark
                androidx.compose.runtime.SideEffect {
                    val bars = androidx.core.view.WindowCompat.getInsetsController(window, window.decorView)
                    bars.isAppearanceLightStatusBars = !dark
                    bars.isAppearanceLightNavigationBars = !dark
                }
                if (browserModel.quitRequested) {
                    androidx.compose.runtime.LaunchedEffect(Unit) { finish() }
                }
                Surface(
                    modifier = Modifier.fillMaxSize(),
                    color = Design.chrome().page,
                ) {
                    AdaptiveBrowserRoot(model = browserModel)
                    val source = model.torrentSource
                    if (source != null) {
                        org.gribble.browser.ui.pages.TorrentConsent(model, source) { model.dismissTorrent() }
                    } else {
                        org.gribble.browser.ui.shared.TabDialogs(model)
                        org.gribble.browser.ui.pages.SiteAccessPrompt(model)
                        model.pendingDownload?.let { offer ->
                            DownloadPrompt(offer, model.engine.blobs.pending, model::dismissDownload) {
                                model.open(org.gribble.browser.model.ChromePage.Downloads)
                            }
                        }
                    }
                }
            }
        }
    }
}
