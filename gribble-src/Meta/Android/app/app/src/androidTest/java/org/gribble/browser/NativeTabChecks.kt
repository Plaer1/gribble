package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import android.view.MotionEvent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.nativeTabChecks(app: Application, ui: (() -> Unit) -> Unit, mode: String) {
    app.getSharedPreferences("gribble_settings",0).edit().putString("startup","dashboard").remove("elementStyles").commit()
    if (mode == "native-compare") {
        val prefs = org.gribble.browser.data.UserSettings(app)
        prefs.darkEnabled = true
        prefs.darkOptions = org.json.JSONObject(org.gribble.browser.engine.AppearancePolicy.defaults)
            .put("detectDarkTheme",false).toString()
        prefs.darkOverrides = "{}"
        prefs.background = """{"enabled":false,"pattern":"none","controls":{}}"""
    }
    if (mode == "native-site-fixes") {
        check(!app.filesDir.resolve("appearance-data.json").exists())
        val prefs = org.gribble.browser.data.UserSettings(app)
        prefs.allowDataChecks = false
        prefs.darkEnabled = true
        prefs.darkOptions = org.json.JSONObject(org.gribble.browser.engine.AppearancePolicy.defaults)
            .put("detectDarkTheme",false).toString()
        prefs.darkOverrides = "{}"
    }
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    var id = -1
    val first = "https://example.com/"
    val second = "https://example.org/"
    fun await(label: String, test: () -> Boolean) {
        val deadline = SystemClock.elapsedRealtime() + 20000
        while (SystemClock.elapsedRealtime() < deadline) {
            var ok = false
            ui { ok = test() }
            if (ok) return
            SystemClock.sleep(150)
        }
        ui { error("Timed out at $label, active=${model.activeTab} error=${model.engine.nativeTab?.problem}") }
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.openNativeTab()
            id = model.activeTabId
            check(model.activeTab?.native == true)
            check(!model.engine.load("http://example.com/",id))
            check(!model.engine.load("http://example.com/",id,"a=b"))
            check(!model.engine.load(first,id,""))
            check(model.engine.load(first,id,"a=b"))
            check(model.engine.nativeTab?.deferred==true)
            model.engine.stop(id)
            check(model.engine.nativeTab?.deferred==false)
            check(model.engine.load(first,id,"superseded=1"))
            model.openUrl(first)
        }
        await("first") {
            model.engine.nativeTab?.ready == true && model.activeTab?.title == "Example Domain" &&
                !model.isLoading && model.library.history.firstOrNull()?.url == first
        }
        if (mode == "native-sleep") {
            sleepChecks(model,ui,::await)
            return
        }
        if (mode == "native-private") {
            privateTabChecks(app,model,ui,::await)
            return
        }
        if (mode == "native-multiple") {
            val view=requireNotNull(model.engine.nativeTab?.surface)
            val samples=java.util.concurrent.LinkedBlockingQueue<String>()
            var token=0
            ui {
                token=view.monitorPerformance { samples.offer(it.getString(2)) }
                model.settings.previewMemory=true
                model.tabControls.previewing=model.activeTabId
            }
            findVisible("Page thumbnail")
            val reading=requireNotNull(samples.poll(5,java.util.concurrent.TimeUnit.SECONDS))
            check(reading.isNotBlank())
            Thread.sleep(600)
            val bitmap=requireNotNull(uiAutomation.takeScreenshot())
            app.cacheDir.resolve("strip-native-preview.png").outputStream().use {
                bitmap.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
            bitmap.recycle()
            findVisible("Dismiss preview",true)
            ui { samples.clear() }
            check(samples.poll(4,java.util.concurrent.TimeUnit.SECONDS)!=null)
            ui { view.stopMonitoring(token) }
            var local=0
            ui {
                model.newTab("",false,gribble=false)
                local=model.activeTabId
                check(model.engine.loadLocalHtml("<title>Local</title><body style='background:#e1f0eb'><h2>WebView</h2>Local page</body>",local))
                model.selectTab(id)
                model.settings.dragTiles=true
                model.dropTile(local,id,true)
            }
            await("mixed tiles") {
                model.tiledIds==listOf(id,local) && view.isShown && model.engine.webViewForTab(local)?.isShown==true
            }
            Thread.sleep(650)
            val mixed=requireNotNull(uiAutomation.takeScreenshot())
            app.cacheDir.resolve("strip-mixed-tiles.png").outputStream().use {
                mixed.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
            mixed.recycle()
            ui {
                model.closeSplit()
                model.dropTile(local,id,false)
            }
            findVisible("Page appearance")
            Thread.sleep(750)
            val narrow=requireNotNull(uiAutomation.takeScreenshot())
            app.cacheDir.resolve("strip-narrow-tiles.png").outputStream().use {
                narrow.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
            narrow.recycle()
            findVisible("Page appearance",true)
            findVisible("Dark Reader")
            findVisible("Patterns")
            sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK)
            waitForIdleSync()
            ui {
                model.selectTab(local)
                check(model.tiles!=null)
                model.selectTab(id)
                check(model.engine.nativeTab?.surface===view)
                model.closeTab(local)
                check(model.tiles==null)
                model.settings.dragTiles=false
            }
            multipleChecks(app,model,ui,::await)
            return
        }
        if (mode == "native-compare") {
            compareStyleChecks(model,ui)
            return
        }
        if (mode == "native-website-prefs") {
            nativeWebsiteChecks(model,ui,::await)
            return
        }
        if (mode == "native-site-fixes") {
            liveSiteFixChecks(app,model,ui,::await)
            return
        }
        if (mode == "native-blocking") {
            nativeBlockingChecks(model,ui,::await)
            return
        }
        if (mode == "page-find") {
            pageFindChecks(model,ui,::await)
            return
        }
        SystemClock.sleep(1200)
        uiAutomation.takeScreenshot()?.let { image ->
            app.cacheDir.resolve("settled-page.png").outputStream().use { image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it) }
            image.recycle()
        }
        // The renderer should return only the latest request, never a canceled ticket.
        var stale = false
        var result: String? = null
        ui {
            val surface = model.engine.nativeTab!!.surface!!
            surface.startPick(2) { _,_,_ -> stale = true }
            surface.cancelPick()
            surface.startPick(3) { host,mode,selector ->
                result = "$host/$mode/$selector"
            }
        }
        SystemClock.sleep(800)
        ui {
            val surface = model.engine.nativeTab!!.surface!!
            val now = SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
                val touch = MotionEvent.obtain(now,now,action,surface.width*.5f,surface.height*.42f,0)
                try { surface.dispatchTouchEvent(touch) } finally { touch.recycle() }
            }
        }
        await("picker") { result != null }
        ui {
            check(!stale && result!!.startsWith("example.com/3/") && result!!.substringAfterLast('/').isNotBlank()) { "Bad picker result $result" }
            check(model.settings.elementStyles == "{}")
            model.engine.nativeTab!!.refresh()
        }
        ui {
            val renderer = model.engine.nativeTab!!.surface
            check(renderer != null)
            model.newTab("")
            check(model.engine.webViewForTab(model.activeTabId) != null)
            model.selectTab(id)
            check(model.activeTabId == id && model.engine.nativeTab?.surface === renderer)
            check(model.engine.webViewForTab(id) == null)
            model.openUrl(second)
        }
        await("second") { model.canGoBack && !model.isLoading && model.activeTab?.url == second }
        ui { model.goBack() }
        await("back") { model.activeTab?.url == first && model.canGoForward && !model.isLoading }
        ui { model.goForward() }
        await("forward") { model.activeTab?.url == second && !model.isLoading }
        ui { model.settings.tabMonitor = true }
        SystemClock.sleep(2300)
        val monitor = requireNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("native-monitor.png").outputStream().use {
                monitor.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { monitor.recycle() }
        ui { model.settings.tabMonitor = false }
        taskUsageChecks(model,ui)
        ui {
            check(model.engine.webViewForTab(id) == null)
            check(model.engine.closeTab(id))
            check(model.engine.nativeTab == null)
        }
        await("cleanup") { app.cacheDir.resolve("native-tabs").listFiles().orEmpty().isEmpty() }
    } finally {
        ui { activity.finish() }
    }
}
