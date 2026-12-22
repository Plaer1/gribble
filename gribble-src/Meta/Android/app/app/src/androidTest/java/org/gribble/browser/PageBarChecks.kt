package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.webkit.WebView
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

internal fun Instrumentation.pageBarChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val before = UserSettings(app)
    val oldPin = before.pinScrollbars
    val oldShow = before.scrollbars
    before.scrollbars = false
    before.pinScrollbars = false
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    lateinit var view: WebView
    fun capture(name: String) {
        waitForIdleSync()
        Thread.sleep(1000)
        val image = checkNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("bars-$name.png").outputStream().use {
                image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { image.recycle() }
    }
    fun verify(pin: Boolean, show: Boolean) {
        val saved = UserSettings(app)
        check(saved.pinScrollbars == pin && saved.scrollbars == show)
        check(view.isVerticalScrollBarEnabled == (pin || show))
        check(view.isHorizontalScrollBarEnabled == (pin || show))
        check(view.isScrollbarFadingEnabled == !pin)
        check(JSONObject(saved.liveWebsiteStyle(false)).getJSONObject("appearance").getBoolean("alwaysShowScrollbars") == pin)
        check(view === model.engine.webViewForTab(model.activeTabId))
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.newTab("about:blank",gribble=false)
            view = checkNotNull(model.engine.webViewForTab(model.activeTabId))
            view.loadDataWithBaseURL(null,"<meta name=viewport content='width=device-width'><body style='background:white'><div style='height:5000px;width:1200px'>Scrollable page</div>", "text/html","UTF-8",null)
            verify(false,false)
            model.open(ChromePage.Settings)
        }
        findVisible("Search settings",true)
        waitForIdleSync()
        Thread.sleep(500)
        sendStringSync("fading")
        findVisible("Page scrollbars",true)
        findVisible("Always show scrollbars",true)
        capture("settings")
        ui {
            verify(true,false)
            model.closePage()
        }
        capture("pinned")
        ui {
            view.scrollTo(130,650)
            check(view.scrollY > 0)
        }
        capture("moved")
        ui {
            val staged = PhoneControls()
            check(!staged.seed(model.settings,true).getBoolean("webViewScrollbars"))
            check(staged.stage("phone-control/webViewScrollbars/true"))
            verify(true,false)
            PhoneControls.prepare(staged.result())(model)
            verify(true,true)
            model.settings.pinScrollbars = false
            model.engine.updateViews()
            view.scrollBy(0,200)
            verify(false,true)
        }
        capture("faded")
    } finally {
        ui {
            before.pinScrollbars = oldPin
            before.scrollbars = oldShow
            activity.finish()
        }
        waitForIdleSync()
    }
}
