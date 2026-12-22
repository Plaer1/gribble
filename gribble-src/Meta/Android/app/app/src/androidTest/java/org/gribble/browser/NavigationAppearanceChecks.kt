package org.gribble.browser

import android.app.Activity
import android.graphics.Bitmap
import android.view.ViewGroup
import android.view.MotionEvent
import android.os.SystemClock
import android.webkit.*
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.GribbleEngineBox
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

internal fun navigationAppearanceChecks(activity: Activity, ui: (() -> Unit) -> Unit, quietPage: Boolean = false) {
    val root = "https://route.invalid"
    val pixel = java.io.ByteArrayOutputStream().apply {
        val bitmap = Bitmap.createBitmap(2,2,Bitmap.Config.ARGB_8888)
        bitmap.eraseColor(android.graphics.Color.GREEN)
        bitmap.compress(Bitmap.CompressFormat.PNG,100,this)
        bitmap.recycle()
    }.toByteArray()
    val blocked = CountDownLatch(1)
    val release = CountDownLatch(1)
    val finished = AtomicInteger()
    lateinit var engine: GribbleEngineBox
    lateinit var view: WebView
    lateinit var prefs: UserSettings
    var address = ""
    var snapshot = ""
    fun evaluate(script: String): String {
        val done = CountDownLatch(1)
        var result = ""
        ui { view.evaluateJavascript(script) { result = it; done.countDown() } }
        check(done.await(15,TimeUnit.SECONDS))
        return result
    }
    fun awaitPage(path: String, painted: Boolean) {
        var result = ""
        repeat(120) {
            result = evaluate("location.pathname + ':' + (document.documentElement.dataset.gribbleEngine || '')")
            var matches = false
            ui { matches = address == root+path && snapshot == address }
            if (matches && org.json.JSONTokener(result).nextValue() == path+":"+(if (painted) "cssFilter" else "")) return
            Thread.sleep(100)
        }
        error("Expected $path painted=$painted, observed $result, address=$address, snapshot=$snapshot, finishes=$finished")
    }
    ui {
        prefs = UserSettings(activity.application)
        prefs.darkEnabled = true
        prefs.darkOverrides = "{}"
        prefs.darkOptions = JSONObject(AppearancePolicy.defaults).apply {
            getJSONObject("theme").put("engine","cssFilter")
            put("detectDarkTheme",false)
            put("disabledFor",JSONArray().put("route.invalid/skip"))
        }.toString()
        engine = GribbleEngineBox()
        engine.bindSettings(prefs)
        engine.setJavaScriptEnabled(true)
        engine.onTabsChanged = { snapshot = it.firstOrNull()?.url.orEmpty() }
        engine.onUrlChanged = { _, url -> address = url }
        engine.onLoadFinished = { _, _ -> finished.incrementAndGet() }
        engine.newTab()
        view = requireNotNull(engine.webViewForTab(1))
        activity.addContentView(view,ViewGroup.LayoutParams(480,600))
    }
    try {
        ui {
            val original = view.webViewClient
            view.webViewClient = object : WebViewClient() {
                override fun onPageStarted(v: WebView,u: String,b: Bitmap?) = original.onPageStarted(v,u,b)
                override fun onPageFinished(v: WebView,u: String) = original.onPageFinished(v,u)
                override fun onPageCommitVisible(v: WebView,u: String) = original.onPageCommitVisible(v,u)
                override fun doUpdateVisitedHistory(v: WebView,u: String,r: Boolean) = original.doUpdateVisitedHistory(v,u,r)
                override fun shouldInterceptRequest(v: WebView, r: WebResourceRequest): WebResourceResponse {
                    if (r.url.path == "/slow.png") {
                        blocked.countDown()
                        release.await(60,TimeUnit.SECONDS)
                        return WebResourceResponse("image/png",null,pixel.inputStream())
                    }
                    return WebResourceResponse("text/html","UTF-8",
                        "<html><body>Route test<img style='position:fixed;inset:0;width:100%;height:100%' src='/slow.png'></body></html>".byteInputStream())
                }
            }
            engine.load("$root/read",1)
        }
        check(blocked.await(30,TimeUnit.SECONDS))
        awaitPage("/read",true)
        check(finished.get()==0)
        check(evaluate("!!(window.firstStyle = document.querySelector('style'))")=="true")
        release.countDown()
        repeat(100) { if (finished.get()==0) Thread.sleep(100) }
        check(finished.get()==1)
        imageSelectionChecks(view,"$root/read",ui)
        // Use a real tap. WebView can skip history entries added without user activation.
        evaluate("window.onclick = () => history.pushState(null,'','/more')")
        ui {
            val down = SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
                val event = MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,125f,150f,0)
                try { view.dispatchTouchEvent(event) } finally { event.recycle() }
            }
        }
        awaitPage("/more",true)
        check(evaluate("firstStyle.isConnected")=="true")
        evaluate("history.replaceState(null,'','/skip')")
        awaitPage("/skip",false)
        check(evaluate("!firstStyle.isConnected")=="true")
        ui { check(engine.back(1)) { "No back entry among ${view.copyBackForwardList().size} entries" } }
        awaitPage("/read",true)
        ui { prefs.darkEnabled=false; engine.refreshAppearance() }
        awaitPage("/read",false)
        val previousBackground = prefs.background
        val previousOptions = prefs.darkOptions
        val options = JSONObject(previousOptions).put("detectDarkTheme",true)
        options.getJSONObject("theme").put("useBrowserBackground",true)
        val rules = options.getJSONObject("localFixes")
        rules.put("detector","route.invalid\n\nTARGET\nhtml\n\nMATCH\n.night-mode")
        fun refresh() = ui {
            prefs.darkOptions = options.toString()
            engine.refreshAppearance()
        }
        fun expectBackdrop(visible: Boolean) {
            repeat(60) {
                var present = false
                ui { present = engine.backdrop(1) != null }
                if (present==visible) return
                Thread.sleep(80)
            }
            error("Expected website backdrop visible=$visible")
        }
        try {
            ui {
                prefs.background=JSONObject(previousBackground).put("pattern","dots").put("enabled",true).toString()
                prefs.darkEnabled=true
            }
            // The page looks dark but its specific authored marker has not arrived.
            evaluate("document.documentElement.style.backgroundColor='black'")
            refresh()
            val policy = AppearancePolicy.evaluate(activity,prefs,"$root/read")
            check(policy.getJSONArray("detectorHints").length()==1)
            awaitPage("/read",true)
            expectBackdrop(true)
            check(evaluate("typeof gribblePaint.retryHint === 'function'")=="true")
            if (quietPage) {
                // The old timer exhausted all attempts in 27 seconds on an idle page.
                Thread.sleep(32000)
                awaitPage("/read",true)
                expectBackdrop(true)
            }
            evaluate("document.documentElement.classList.add('night-mode')")
            awaitPage("/read",false)
            expectBackdrop(false)
            check(evaluate("!gribblePaint.retryHint")=="true")

            // A target created after paint must also wake the detector.
            evaluate("document.documentElement.classList.remove('night-mode')")
            rules.put("detector","route.invalid\n\nTARGET\n#theme-root\n\nMATCH\n.midnight")
            refresh()
            awaitPage("/read",true)
            expectBackdrop(true)
            evaluate("document.body.insertAdjacentHTML('beforeend','<div id=theme-root class=midnight></div>')")
            awaitPage("/read",false)
            expectBackdrop(false)
            evaluate("document.getElementById('theme-root').remove()")
            rules.put("detector","route.invalid\n\nTARGET\nhtml\n\nMATCH\n.night-mode")
            // An explicit site rule takes precedence and cancels the pending check.
            refresh()
            awaitPage("/read",true)
            options.put("enabledFor",JSONArray().put("route.invalid"))
            refresh()
            repeat(50) { if (evaluate("!!gribblePaint.retryHint")=="true") Thread.sleep(50) }
            check(evaluate("!gribblePaint.retryHint")=="true")
            evaluate("document.documentElement.classList.add('night-mode')")
            Thread.sleep(600)
            awaitPage("/read",true)
            expectBackdrop(true)

            // Generic detection converts CSS Color 4 values to sRGB before luminance.
            rules.put("detector","")
            options.put("enabledFor",JSONArray())
            evaluate("document.documentElement.classList.remove('night-mode');document.documentElement.style.backgroundColor='color(srgb 0.05 0.1 0.1)'")
            refresh()
            awaitPage("/read",false)
            expectBackdrop(false)
            check(evaluate("document.documentElement.style.backgroundColor='color(srgb 0.95 0.9 1)'; getComputedStyle(document.documentElement).backgroundColor.startsWith('color(')")=="true")
            refresh()
            awaitPage("/read",true)
            expectBackdrop(true)
            evaluate("document.body.style.backgroundColor='color(srgb 0 0 0 / .85)'")
            options.getJSONObject("theme").put("contrast",101)
            refresh()
            awaitPage("/read",false)
            expectBackdrop(false)
        } finally {
            ui {
                prefs.background=previousBackground
                prefs.darkOptions=previousOptions
                prefs.darkEnabled=false
            }
        }
        check(finished.get()==1)
    } finally {
        release.countDown()
        ui {
            (view.parent as? ViewGroup)?.removeView(view)
            engine.close()
        }
    }
}
