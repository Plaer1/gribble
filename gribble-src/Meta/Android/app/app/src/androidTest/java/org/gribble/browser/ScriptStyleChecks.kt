package org.gribble.browser

import android.app.Application
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.GribbleEngineBox

/** Isolated, network-free, HTTPS-origin WebView fixtures. Run BrowserChecks with only=scripts. */
internal fun scriptStyleChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val store = app.getSharedPreferences("gribble_settings", 0)
    val original = store.all
    val prefs = UserSettings(app)
    lateinit var box: GribbleEngineBox
    fun load(url: String, custom: String, extra: String = "") {
        val done = CountDownLatch(1)
        ui {
            prefs.userScriptsText = custom
            box.onLoadFinished = { _, _ -> done.countDown() }
            val html = """<!doctype html><html><head>$extra</head><body>
                <p id="test">Sample</p>
                <div data-testid="directory-content"></div>
                <div><span data-testid="latest-commit-details"></span></div>
                </body></html>"""
            check(box.loadHtml(html,1,url))
        }
        check(done.await(20,TimeUnit.SECONDS)) { "Script fixture failed to load" }
    }
    fun expect(script: String) {
        repeat(30) {
            val done = CountDownLatch(1)
            var answer = ""
            ui { check(box.devToolsEval(1,script) { answer=it; done.countDown() }) }
            check(done.await(5,TimeUnit.SECONDS))
            if (answer=="true") return
            Thread.sleep(100)
        }
        val done = CountDownLatch(1)
        var detail = ""
        ui { box.devToolsEval(1, """[location.href,document.querySelectorAll('[data-gribble-repository-file-list]').length,window.__gribbleGithub,getComputedStyle(document.querySelector('#test')).fontFamily,getComputedStyle(document.querySelector('#test')).getPropertyValue('--fixture'),window.__gribbleFont?.status,window.runs,document.head.innerHTML.slice(0,150)]""") { detail=it;done.countDown() } }
        done.await(3,TimeUnit.SECONDS)
        error("Script check failed: ${box.consoleSnapshot().takeLast(5)} $detail $script")
    }
    val comic = "getComputedStyle(document.querySelector('#test')).fontFamily.includes('Comic Clank')"
    val css = "getComputedStyle(document.querySelector('#test')).getPropertyValue('--fixture').trim()"
    val github = "document.querySelectorAll('[data-gribble-repository-file-list]').length"
    val count = "window.runs=(window.runs||0)+1;"
    val repo = "https://github.com/fixture/test"
    try {
        ui {
            prefs.autoScripts=true
            prefs.autoStyle=true
            prefs.userStyleText="#test { --fixture: enabled; }"
            prefs.comicStyle=true
            prefs.github=true
            box=GribbleEngineBox()
            box.bindSettings(prefs)
            box.setJavaScriptEnabled(true)
            check(box.newTab())
            box.webViewForTab(1)!!.layout(0,0,800,1200)
        }
        load(repo, "const broken = ;")
        expect("$github === 1 && $comic && $css === 'enabled'")
        load("https://example.invalid/test", count + "throw new Error('fixture')",
            """<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'none'; font-src 'none'">""")
        expect("window.runs===1 && $github===0 && $comic && $css==='enabled' && window.__gribbleFont.status==='loaded'")
        ui {
            prefs.userStyleText=""
            prefs.comicStyle=false
            box.refreshUserStyles()
        }
        expect("window.runs===1 && !($comic) && !$css && !document.getElementById('gribble-user-css')")
        ui {
            prefs.userStyleText="#test { --fixture: changed; }"
            box.refreshUserStyles()
        }
        expect("window.runs===1 && $css==='changed'")
        ui {
            prefs.autoStyle=false
            box.refreshUserStyles()
        }
        expect("window.runs===1 && !$css")
        ui {
            prefs.autoScripts=false
            prefs.github=false
        }
        load(repo,count)
        expect("!window.runs && $github===0 && !($comic) && !$css")
        ui {
            box.setUserScripts(listOf(count))
            check(box.injectUserScripts(1))
        }
        expect("window.runs===1")
        ui {
            box.setJavaScriptEnabled(false)
            check(!box.injectUserScripts(1))
        }
    } finally {
        ui { box.close() }
        val restore = store.edit()
        for (key in listOf("autoScripts","autoStyle","userStyleText","userScriptsText","comicStyle","github")) {
            when (val value = original[key]) {
                is String -> restore.putString(key,value)
                is Boolean -> restore.putBoolean(key,value)
                else -> restore.remove(key)
            }
        }
        restore.commit()
    }
}
