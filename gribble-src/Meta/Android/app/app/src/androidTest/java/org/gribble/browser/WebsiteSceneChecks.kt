package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.webkit.WebView
import androidx.core.view.allViews
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.ui.shared.SceneView
import org.json.JSONObject
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun Instrumentation.websiteSceneChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    lateinit var view: WebView
    val options = JSONObject(AppearancePolicy.defaults).put("detectDarkTheme",false)
    val theme = options.getJSONObject("theme").put("useBrowserBackground",true)
    val scene = JSONObject("""{"pattern":"dots","enabled":true,"lowMotion":true,"controls":{},"intensity":1,"size":2.3}""")
    var id = 0
    fun expect(label: String, background: Boolean = false, condition: String) {
        var actual = ""
        repeat(60) {
            val done = CountDownLatch(1)
            ui {
                val target = if (background) activity.window.decorView.allViews.filterIsInstance<SceneView>().firstOrNull() else view
                if (target == null || !target.isShown) done.countDown()
                else target.evaluateJavascript(condition) { actual = it; done.countDown() }
            }
            check(done.await(4,TimeUnit.SECONDS))
            if (actual=="true") return
            SystemClock.sleep(100)
        }
        val detail = CountDownLatch(1)
        ui { view.evaluateJavascript("""[location.href,document.documentElement.dataset.gribbleEngine,...['html','body','#root','.app-shell','main','aside','.photo'].map(s=>document.querySelector(s)&&getComputedStyle(document.querySelector(s))[s==='.photo'?'backgroundImage':'backgroundColor'])]""") { actual=it;detail.countDown() } }
        detail.await(2,TimeUnit.SECONDS)
        error("$label returned $actual for $condition")
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.updateJavaScript(true)
            model.settings.darkOverrides = "{}"
            model.settings.background = scene.toString()
            model.settings.darkOptions = options.toString()
            model.updateForceDark(true)
            model.newTab("",false)
            id = model.activeTabId
            view = requireNotNull(model.engine.webViewForTab(id))
            check(model.engine.loadHtml("""<!doctype html><meta name="viewport" content="width=device-width">
                <style>body{background:white;margin:0}h1{padding:24px}</style><body><h1>Gribble</h1></body>""",id,"https://scene-test.invalid/"))
        }
        val location = IntArray(2)
        for (engine in listOf("dynamicTheme","staticTheme","cssFilter","svgFilter")) for (mode in listOf(1,0)) {
            val dark = mode==1
            val label = "$engine/$mode"
            val base = if (dark) "#243549" else "#f9ebcf"
            theme.put("engine",engine).put("mode",mode)
            scene.put("baseColor",base)
            ui {
                model.settings.darkOptions = options.toString()
                model.settings.background = scene.toString()
                model.engine.refreshAppearance()
            }
            expect(label,condition="""document.documentElement.dataset.gribbleEngine === '$engine' &&
                !globalThis.gribbleScene && !document.querySelector('canvas') &&
                getComputedStyle(document.documentElement).backgroundColor === 'rgba(0, 0, 0, 0)' && getComputedStyle(document.body).backgroundColor === 'rgba(0, 0, 0, 0)'""")
            val ink = if (dark) "98, 199, 232" else "36, 105, 216"
            expect(label,true,"document.querySelector('#scene > div')?.style.backgroundImage.includes('$ink')")
            ui {
                check(model.engine.backdrop(id)?.dark==dark && JSONObject(model.engine.backdrop(id)!!.json).getString("baseColor")==base) { model.engine.backdrop(id).toString() }
                check(model.engine.webViewForTab(id) === view)
                view.getLocationOnScreen(location)
            }
            SystemClock.sleep(600)
            val image = requireNotNull(uiAutomation.takeScreenshot())
            try {
                val target = android.graphics.Color.parseColor(base)
                val x = location[0]+view.width/2
                val y = location[1]+view.height/2
                val color = image.getPixel(x,y)
                check(listOf(0,8,16).all { shift ->
                    kotlin.math.abs((color shr shift and 255)-(target shr shift and 255)) < 18
                }) { "$label expected $base, saw ${color.toUInt().toString(16)}" }
                var foreground = 0
                for (row in location[1]+15 until location[1]+350 step 2) {
                    for (col in location[0]+20 until x step 2) {
                        val contrast = androidx.core.graphics.ColorUtils.calculateContrast(image.getPixel(col,row),target)
                        if (contrast >= 4.5) foreground++
                    }
                }
                check(foreground > 60) { "$label missing contrasting text ($foreground samples)" }
            } finally { image.recycle() }
            if (dark && engine == "dynamicTheme") {
                ui { model.updateJavaScript(false) }
                SystemClock.sleep(600)
                ui {
                    check(!view.settings.javaScriptEnabled)
                    check(activity.window.decorView.allViews.none { it is SceneView })
                }
                val paused = requireNotNull(uiAutomation.takeScreenshot())
                try {
                    val pixel = paused.getPixel(location[0]+view.width/2,location[1]+view.height/2)
                    check(android.graphics.Color.red(pixel) < 70 && android.graphics.Color.blue(pixel) in 55..95) {
                        "Missing dark base with scripts off: ${pixel.toUInt().toString(16)}"
                    }
                } finally { paused.recycle() }
                ui { model.updateJavaScript(true) }
                expect("restored",true,"document.querySelector('#scene > div')?.style.backgroundImage.includes('$ink')")
            }
        }
        // An already-dark app can have several full-height, opaque roots.
        theme.put("engine","dynamicTheme").put("mode",1)
        ui {
            model.settings.darkOptions = options.toString()
            check(model.engine.loadHtml("""<!doctype html><meta name="color-scheme" content="dark">
                <style>html,body,#root,.app-shell,main,aside{background:#111;color:white;min-height:100vh}
                .photo{background-image:linear-gradient(blue,green)}</style>
                <body><div id="root"><div class="app-shell"><main>Article</main><aside>Side</aside>
                <div class="photo">Image</div></div></div></body>""",id,"https://scene-test.invalid/dark"))
        }
        val visible = """document.documentElement.dataset.gribbleEngine==='dynamicTheme' &&
            ['html','body','#root','.app-shell'].every(s=>getComputedStyle(document.querySelector(s)).backgroundColor==='rgba(0, 0, 0, 0)') &&
            ['main','aside'].every(s=>/[,/]\s*0\.64\)$/.test(getComputedStyle(document.querySelector(s)).backgroundColor)) &&
            getComputedStyle(document.querySelector('.photo')).backgroundImage.includes('gradient')"""
        expect("dark application", condition=visible)
        expect("replace wrapper",condition="""(document.querySelector('.app-shell').outerHTML=document.querySelector('.app-shell').outerHTML,true)""")
        SystemClock.sleep(350)
        expect("new wrapper",condition=visible)
        theme.put("engine","svgFilter").put("mode",0)
        fun togglePattern(enabled: Boolean, pattern: String) {
            ui {
                model.settings.background = scene.put("pattern",pattern).put("enabled",enabled).toString()
                model.engine.refreshAppearance()
            }
        }
        fun expectNoPattern(label: String) {
            expect(label,condition="""document.documentElement.dataset.gribbleEngine === 'svgFilter' &&
                getComputedStyle(document.documentElement).backgroundColor !== 'rgba(0, 0, 0, 0)'""")
            SystemClock.sleep(350)
            ui {
                check(model.engine.backdrop(id)==null)
                check(model.engine.webViewForTab(id) === view)
            }
        }
        ui {
            model.settings.darkOptions = options.apply { theme.put("useBrowserBackground",false) }.toString()
            model.engine.refreshAppearance()
        }
        expectNoPattern("dots require opt-in")
        togglePattern(true,"clanker-emoji-drift")
        expect("drift without theme opt-in",true,"document.querySelector('#scene canvas')?.width > 100")
        togglePattern(false,"clanker-emoji-drift")
        expectNoPattern("wallpaper disabled")
        togglePattern(true,"clanker-emoji-drift")
        expect("artwork",true,"document.querySelector('#scene canvas')?.width > 100 && artwork.kitchen.length > 0")
        SystemClock.sleep(1300)
        val artwork = requireNotNull(uiAutomation.takeScreenshot())
        try {
            var ink = 0
            for (y in location[1]+400 until location[1]+view.height-50 step 3) {
                for (x in location[0]+10 until location[0]+view.width-10 step 3) {
                    val c = artwork.getPixel(x,y)
                    if (android.graphics.Color.red(c) < 214 || android.graphics.Color.green(c) < 200) ink++
                }
            }
            check(ink > 40) { "Missing visible emoji ($ink samples)" }
        } finally { artwork.recycle() }
        ui { model.settings.darkOverrides = """{"scene-test.invalid":false}"""; model.engine.refreshAppearance() }
        expect("excluded",condition="!document.documentElement.dataset.gribbleEngine")
        SystemClock.sleep(350)
        ui {
            check(model.engine.backdrop(id)==null)
            check(activity.window.decorView.allViews.none { it is SceneView })
        }

        // The site supplies its own mode after the original navigation has finished.
        theme.put("engine","dynamicTheme").put("mode",1)
        options.put("detectDarkTheme",true).getJSONObject("localFixes")
            .put("detector","scene-test.invalid\n\nTARGET\nbody\n\nMATCH\n.midnight")
        ui {
            model.settings.darkOverrides="{}"
            model.settings.darkOptions=options.toString()
            model.engine.refreshAppearance()
        }
        expect("waiting",condition="document.documentElement.dataset.gribbleEngine==='dynamicTheme' && !!gribblePaint.retryHint")
        expect("late marker",condition="(document.body.classList.add('midnight'),true)")
        expect("detected",condition="!document.documentElement.dataset.gribbleEngine && !document.querySelector('.darkreader')")
        SystemClock.sleep(250)
        ui {
            check(model.engine.backdrop(id)==null && model.engine.keptWebsiteTheme(id))
            model.showDarkSettings()
        }
        findVisible("Jump to section",true)
        findVisible("Current site",true)
        findVisible("Recoloring skipped · This page has its own dark theme")
        SystemClock.sleep(500)
        val status = checkNotNull(uiAutomation.takeScreenshot())
        try {
            activity.cacheDir.resolve("detector-status.png").outputStream().use {
                status.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { status.recycle() }
        ui {
            model.settings.darkOverrides="""{"scene-test.invalid":true}"""
            model.engine.refreshAppearance()
            check(!model.engine.keptWebsiteTheme(id))
        }
        findVisible("Recoloring requested · explicit host choice")
    } finally { ui { activity.finish() } }
}
