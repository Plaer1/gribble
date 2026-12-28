package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.view.MotionEvent
import android.webkit.WebView
import androidx.compose.ui.geometry.Offset
import org.gribble.browser.ui.shared.PressTarget
import org.gribble.browser.ui.shared.WebPress
import org.gribble.browser.ui.shared.webCenter
import org.gribble.browser.ui.shared.webPull
import org.gribble.browser.ui.shared.webOffsets
import org.gribble.browser.ui.shared.probePress
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.data.*
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun Instrumentation.selectionChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    val provider = Provider("custom:offline","Fixture","offline","https://search.invalid/search","q={{searchTerms}}")
    var id = -1
    try {
        ui {
            activity.window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.apply {
                radialMenu = true
                saveCatalog(builtins + provider)
                searchEngine = provider.key
                lastEngine = ""
                privateSearch = providers.getValue("Wikipedia")
                searchSelectionInBackground = true
            }
            model.updateJavaScript(true)
            model.newTab("",false)
            id = model.activeTabId
            model.openFileHtml("""<!doctype html><meta name="viewport" content="width=device-width">
                <style>body{margin:0;display:grid;place-items:center;height:100vh;font-size:36px}</style>
                <span>Gribble</span>""","selection.html")
        }
        waitForIdleSync()
        Thread.sleep(1500)
        val point = IntArray(2)
        ui {
            val view = requireNotNull(model.engine.webViewForTab(id))
            check(view.isAttachedToWindow)
            view.getLocationOnScreen(point)
            point[0] += view.width / 2
            point[1] += view.height / 2
        }
        var down = SystemClock.uptimeMillis()
        fun touch(action: Int) {
            val event = MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,
                point[0].toFloat(),point[1].toFloat(),0)
            try { sendPointerSync(event) } finally { event.recycle() }
        }
        touch(MotionEvent.ACTION_DOWN)
        Thread.sleep(950)
        touch(MotionEvent.ACTION_UP)
        val latch = CountDownLatch(1)
        var text = ""
        ui {
            model.engine.webViewForTab(id)!!.evaluateJavascript(org.gribble.browser.ui.shared.READ_SELECTION) {
                text = it
                latch.countDown()
            }
        }
        check(latch.await(5,TimeUnit.SECONDS) && text == "\"Gribble\"") { "Selection was $text" }
        // The first press selected the word. A second press must preserve
        // the selection and dispatch the actual WebView menu listener.
        Thread.sleep(600)
        down = SystemClock.uptimeMillis()
        touch(MotionEvent.ACTION_DOWN)
        Thread.sleep(950)
        touch(MotionEvent.ACTION_UP)
        findVisible("Selection", true)
        findVisible("Copy")
        findVisible("Search with Fixture", true)
        findVisible("Search with Fixture?")
        findVisible("CANCEL",true)
        point[1] += 120
        down = SystemClock.uptimeMillis()
        touch(MotionEvent.ACTION_DOWN)
        Thread.sleep(950)
        touch(MotionEvent.ACTION_UP)
        findVisible("Dismiss menu", true)
        waitForIdleSync()
        ui {
            check(model.activeTabId == id && model.tabs.size == 2)
            val background = requireNotNull(model.openSelectionTab(id,true))
            check(model.activeTabId == id && background != id)
            val foreground = requireNotNull(model.openSelectionTab(id,false))
            check(model.activeTabId == foreground)
            model.newTab("",true)
            val privateId = model.activeTabId
            val privateResult = requireNotNull(model.openSelectionTab(privateId,true))
            check(model.activeTabId == privateId && model.tabs.single { it.id == privateResult }.isPrivate)
            check(model.openSelectionTab(-1,false) == null)
            check(model.settings.selectedSearchProvider(true)?.nickname == "wiki")
            check(provider.request("@wiki query").form == "q=%40wiki+query")
        }
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}

// Exercise the real WebView hit test without an activity, network or touch injection.
internal fun pressTargetChecks(app: android.app.Application, ui: (() -> Unit) -> Unit) {
    for ((width,height) in listOf(320f to 470f,360f to 640f,412f to 700f,740f to 300f)) {
        for (origin in listOf(Offset.Zero, Offset(width,0f), Offset(0f,height),
                Offset(width,height), Offset(width/2,height/2), Offset(width-4,height/2))) {
            val center = webCenter(origin,width,height)
            check(kotlin.math.abs(center.x-origin.x) <= 24 && kotlin.math.abs(center.y-origin.y) <= 24)
            for (count in 1..16) {
                val offsets = checkNotNull(webOffsets(count,width,height,264f,false,center))
                check(offsets.size == count + 1 && offsets.last() == Offset.Zero)
                offsets.forEachIndexed { i, point ->
                    val pos = center + point
                    check(pos.x in 24f..width-24f && pos.y in 24f..height-24f)
                    check((0 until i).all { (point - offsets[it]).getDistance() >= 48f })
                }
            }
        }
    }
    val drag = WebPress(Offset.Zero)
    drag.update(Offset(32f,0f))
    check(webPull(checkNotNull(drag.pointer)).x in 1f..32f)
    check(webPull(Offset(120f,0f)) == Offset.Zero)
    drag.finish(Offset(64f,0f))
    check(drag.release == Offset(64f,0f) && drag.pointer == null)
    drag.cancel()
    drag.finish(Offset(64f,0f))
    check(drag.release == null)
    lateinit var web: WebView
    val loaded = CountDownLatch(1)
    try {
        ui {
            web = WebView(app)
            web.settings.javaScriptEnabled = true
            web.layout(0, 0, 900, 1200)
            web.webViewClient = object : android.webkit.WebViewClient() {
                override fun onPageFinished(view: WebView, url: String) { loaded.countDown() }
            }
            web.loadDataWithBaseURL(null, """<!doctype html><meta name="viewport" content="width=device-width">
                <style>body{margin:0;font:24px/50px monospace}img,input{display:block;width:60px;height:50px}</style>
                <span id="word">Gribble</span><div data-copal-context-object="file"><img alt="test"><input></div>""", "text/html", "utf-8", null)
        }
        check(loaded.await(8,TimeUnit.SECONDS))
        val accent = org.gribble.browser.engine.SceneAssets.read(app,"selection-accent.js")
        val tested = CountDownLatch(1)
        var passed = false
        ui {
            web.evaluateJavascript("""
                (() => {
                    const install = ($accent);
                    const word = document.getElementById("word"), range = getSelection();
                    function color() {
                        document.dispatchEvent(new Event("selectionchange"));
                        return getComputedStyle(word, "::selection").backgroundColor;
                    }
                    const initial = color();
                    install(true);
                    range.selectAllChildren(word);
                    const first = color();
                    range.extend(word.firstChild, 3);
                    const drag = color();
                    range.removeAllRanges();
                    color();
                    range.selectAllChildren(word);
                    const second = color();
                    range.removeAllRanges();
                    install(false);
                    return first !== initial && first === drag && first !== second && color() === initial;
                })()
            """.trimIndent()) { passed = it == "true"; tested.countDown() }
        }
        check(tested.await(5,TimeUnit.SECONDS) && passed)
        fun probe(x: Int, y: Int, expected: PressTarget, select: Boolean = false) {
            var actual: PressTarget? = null
            val done = CountDownLatch(1)
            ui {
                if (select) web.evaluateJavascript("getSelection().selectAllChildren(document.getElementById('word'))",null)
                web.evaluateJavascript("window.visualViewport.width", { width ->
                    val scale = 900f / (width.toFloatOrNull() ?: 900f)
                    web.probePress(Offset(x * scale, y * scale)) { actual = it; done.countDown() }
                })
            }
            check(done.await(4,TimeUnit.SECONDS) && actual == expected) { "At ($x,$y) expected $expected, got $actual" }
        }
        probe(10,25,PressTarget.TEXT)
        probe(10,25,PressTarget.SELECTION,true)
        probe(150,25,PressTarget.PAGE)
        probe(15,75,PressTarget.PAGE)
        probe(15,125,PressTarget.FIELD)
        ui { web.evaluateJavascript("document.documentElement.setAttribute('data-openclank-custom-context-menu','')",null) }
        probe(15,75,PressTarget.SITE_MENU)
        probe(15,125,PressTarget.FIELD)
        probe(150,25,PressTarget.PAGE)
        ui { web.evaluateJavascript("document.querySelector('img').setAttribute('data-openclank-native-context-menu','')",null) }
        probe(15,75,PressTarget.PAGE)
    } finally {
        ui { web.destroy() }
    }
}
