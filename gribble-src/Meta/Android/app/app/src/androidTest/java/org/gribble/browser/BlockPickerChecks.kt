package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import android.view.*
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.ElementMode
import org.gribble.browser.model.*
import java.util.concurrent.atomic.AtomicReference

internal fun Instrumentation.blockPickerChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val original = "! keep this line"
    val url = "https://pick.example.org/"
    UserSettings(app).apply {
        startup="dashboard"
        blockContent=true
        privateSession=false
        blockerExceptions=""
        useMyFilters=true
        cosmeticFilters=true
        javaScriptEnabled=true
        filterRules=original
    }
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    fun await(label: String, test: () -> Boolean) {
        repeat(200) {
            var ok = false
            ui { ok = test() }
            if (ok) return
            SystemClock.sleep(120)
        }
        ui { error("$label progress=${model.engine.webViewForTab(model.activeTabId)?.progress} loading=${model.isLoading} ${model.activeTab} ${model.picking} ${model.settings.filterRules}") }
    }
    fun load() {
        // A null history URL makes WebView.url about:blank despite the HTTPS base.
        model.engine.webViewForTab(model.activeTabId)!!.loadDataWithBaseURL(url,"""<meta name=viewport content="width=device-width"><title>Pick</title>
            <div id=advert style="position:fixed;inset:0;background:gold">Advert</div>""","text/html","utf-8",url)
    }
    fun dom(expression: String) {
        val result = AtomicReference<String>()
        await(expression) {
            model.engine.webViewForTab(model.activeTabId)!!.evaluateJavascript(expression) { result.set(it) }
            result.get()=="true"
        }
    }
    fun click(text: String) { findVisible(text,true) }
    fun tap(x: Float, y: Float) {
        val now = SystemClock.uptimeMillis()
        for (a in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
            val e = MotionEvent.obtain(now,SystemClock.uptimeMillis(),a,x,y,0)
            e.source = InputDevice.SOURCE_TOUCHSCREEN
            try { sendPointerSync(e) } finally { e.recycle() }
        }
    }
    fun capture(name: String) {
        SystemClock.sleep(350)
        val shot = checkNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("pick-$name.png").outputStream().use {
                shot.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { shot.recycle() }
    }
    fun pick(mode: ElementMode, native: Boolean) {
        waitForIdleSync()
        SystemClock.sleep(1200)
        click("Site blocking controls")
        findVisible(mode.label)
        if (!native && mode==ElementMode.Zap) capture("tools")
        click(mode.label)
        findVisible(if (mode==ElementMode.Zap) "Stop" else "Cancel")
        SystemClock.sleep(750)
        val pos = IntArray(2)
        ui {
            val view = if (native) model.engine.nativeTab!!.surface!! else model.engine.webViewForTab(model.activeTabId)!!
            view.getLocationOnScreen(pos)
            pos[0]+=view.width/2
            pos[1]+=(view.height*.42f).toInt()
        }
        ui {
            check(model.picking==mode) { "Mode ${model.picking}, ${model.activeTab}" }
            if (!native) {
                val v = model.engine.webViewForTab(model.activeTabId)!!
                check(v.url==url && v.settings.javaScriptEnabled) { "Page ${v.url} JS ${v.settings.javaScriptEnabled}" }
            }
        }
        tap(pos[0].toFloat(), pos[1].toFloat())
        SystemClock.sleep(700)
    }
    fun visible(expected: Boolean) {
        SystemClock.sleep(700)
        ui { model.beginFind(); model.pageFind.edit("permission") }
        await("find") { model.pageFind.count != null }
        ui {
            check((model.pageFind.count!! > 0)==expected) { "Visibility expected $expected, ${model.settings.filterRules}" }
            model.endFind()
        }
    }
    try {
        ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
        await("startup") { model.tabs.isNotEmpty() }
        ui { model.newTab("",gribble=false) }
        SystemClock.sleep(800)
        ui { load() }
        await("page") { model.activeTab?.url == url && model.activeTab?.isLoading == false }
        dom("location.href=='$url' && document.readyState=='complete'")
        pick(ElementMode.Zap,false)
        dom("!document.querySelector('#advert')")
        click("Stop")
        ui { check(model.settings.filterRules==original); load() }
        dom("!!document.querySelector('#advert')")
        await("reload WebView") { model.activeTab?.isLoading==false }
        pick(ElementMode.Block,false)
        findVisible("Highlight matches")
        capture("web")
        click("Cancel")
        ui { check(model.settings.filterRules==original) }
        dom("!document.querySelector('style[data-gribble-preview]')")
        pick(ElementMode.Block,false)
        findVisible("Highlight matches")
        ui {
            for (rule in listOf("other.example##p","pick.example.org##p\n##body","pick.example.org##+js(test)"))
                check(runCatching { model.savePickedFilter(model.activeTabId,url,"pick.example.org",rule) }.isFailure)
            check(model.settings.filterRules==original)
        }
        click("Save filter")
        val web = "$original\npick.example.org###advert\n"
        await("WebView save") { model.settings.filterRules==web }
        val hidden = "getComputedStyle(document.querySelector('#advert')).display=='none'"
        dom(hidden)
        ui { load() }
        SystemClock.sleep(500)
        dom(hidden)
        ui {
            model.picking=ElementMode.Block
            try {
                model.savePickedFilter(model.activeTabId,url,"pick.example.org","pick.example.org###advert")
                check(model.settings.filterRules==web)
                check(runCatching { model.savePickedFilter(-1,url,"pick.example.org","pick.example.org##a") }.isFailure)
                model.settings.useMyFilters=false
                check(runCatching { model.savePickedFilter(model.activeTabId,url,"pick.example.org","pick.example.org##a") }.isFailure)
            } finally {
                model.picking=null
                model.settings.useMyFilters=true
            }
            model.newTab("https://example.com/",gribble=true)
        }
        fun ready() = model.engine.nativeTab?.let { it.ready && !it.loading && !it.applyingFilters } == true
        await("Gribble") { ready() && model.activeTab?.title=="Example Domain" }
        visible(true)
        pick(ElementMode.Zap,true)
        click("Stop")
        visible(false)
        ui { check(model.settings.filterRules==web); model.reload() }
        SystemClock.sleep(800)
        await("reload") { ready() }
        visible(true)
        pick(ElementMode.Block,true)
        click("Cancel")
        visible(true)
        pick(ElementMode.Block,true)
        capture("panel")
        val button = IntArray(2)
        ui {
            check(model.settings.filterRules==web)
            val surface = model.engine.nativeTab!!.surface!!
            surface.getLocationOnScreen(button)
            button[0]+=surface.width/2
            button[1]+=surface.height-(48*activity.resources.displayMetrics.density).toInt()
        }
        tap(button[0].toFloat(),button[1].toFloat())
        await("native save") { ready() && model.picking==null && model.settings.filterRules.startsWith(web+"example.com##") }
        visible(false)
        ui { model.reload() }
        SystemClock.sleep(800)
        await("saved reload") { ready() }
        visible(false)
        ui { check(UserSettings(app).filterRules==model.settings.filterRules && model.settings.elementStyles=="{}") }
    } finally { ui { activity.finish() } }
}
