package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.SiteTheme
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun Instrumentation.siteThemeChecks(app: Application, ui: (() -> Unit) -> Unit) {
    UserSettings(app).apply {
        startup = "dashboard"
        privateSession = false
        darkEnabled = false
        darkOverrides = "{}"
        javaScriptEnabled = true
        darkOptions = JSONObject(AppearancePolicy.defaults).put("detectDarkTheme",false).toString()
        background = """{"enabled":false,"pattern":"none","controls":{}}"""
    }
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    fun await(label: String, test: () -> Boolean) {
        val end = SystemClock.elapsedRealtime()+20000
        while (SystemClock.elapsedRealtime()<end) {
            var ok = false
            ui { ok = test() }
            if (ok) return
            SystemClock.sleep(130)
        }
        ui { error("$label ${model.activeTab} ${model.engine.siteTheme(model.activeTabId)} ${model.engine.nativeTab?.problem}") }
    }
    fun capture(name: String) {
        SystemClock.sleep(450)
        val image = checkNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("skin-$name.png").outputStream().use {
                image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { image.recycle() }
    }
    try {
        ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
        await("startup") { model.tabs.isNotEmpty() }
        val url = "https://example.com/"
        ui { model.newTab(url,gribble=true) }
        await("original") { !model.isLoading && model.activeTab?.title=="Example Domain" }
        findVisible("Dark Reader · Open site controls",true)
        findVisible("example.com",true)
        findVisible("Always on",true)
        await("applied") { model.engine.nativeTab?.siteTheme == SiteTheme.Dark }
        findVisible("Gribble · Dark mode applied")
        capture("settings")
        var nativeId = 0
        ui {
            model.closePage()
            nativeId = model.activeTabId
        }
        findVisible("Dark mode active · Open site controls")
        capture("moon")
        ui {
            val options = JSONObject(model.settings.darkOptions)
            options.getJSONObject("theme").put("mode",0)
            model.settings.darkOptions = options.toString()
            model.engine.refreshAppearance()
        }
        await("light") { model.engine.nativeTab?.siteTheme == SiteTheme.Light }
        findVisible("Light mode active · Open site controls")
        capture("sun")
        val prefs = model.settings
        val saved = listOf(prefs.showFeedback,prefs.showHome,prefs.toolbarSearch,prefs.searchAsButton)
        ui {
            prefs.showFeedback = true
            prefs.showHome = true
            prefs.toolbarSearch = true
            prefs.searchAsButton = true
        }
        try {
            findVisible("Feedback")
            findVisible("Show search field")
            val address = findVisible(app.getString(R.string.cd_address))
            check(address.width() >= 100 * activity.resources.displayMetrics.density) { "Address too narrow $address" }
            capture("tools")
        } finally {
            ui {
                prefs.showFeedback = saved[0]
                prefs.showHome = saved[1]
                prefs.toolbarSearch = saved[2]
                prefs.searchAsButton = saved[3]
            }
        }
        ui { model.newTab(url,gribble=false) }
        await("WebView") { !model.isLoading && model.engine.siteTheme(model.activeTabId)==SiteTheme.Light }
        findVisible("Light mode active · Open site controls",true)
        findVisible("WebView · Light mode applied")
        findVisible("example.com",true)
        findVisible("Use default",true)
        await("off") { model.engine.siteTheme(model.activeTabId)==null && model.engine.siteTheme(nativeId)==null }
        ui {
            check(model.settings.darkOverrides=="{}")
            model.closePage()
            model.selectTab(nativeId)
        }
        findVisible("Dark Reader · Open site controls")
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
