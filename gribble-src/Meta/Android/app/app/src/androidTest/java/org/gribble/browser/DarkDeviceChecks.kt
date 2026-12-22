package org.gribble.browser

import android.app.Instrumentation
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject
import org.gribble.browser.ui.pages.solarCoordinates
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun Instrumentation.darkDeviceChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    var id = -1
    val page = "<!doctype html><title>Local document</title><body style='background:white'>Local text</body>"
    val defaults = JSONObject(AppearancePolicy.defaults)
    fun expect(body: String, engine: String) {
        var actual = ""
        repeat(80) {
            val latch = CountDownLatch(1)
            ui {
                check(model.engine.devToolsEval(id,"""[location.href,location.origin,document.body?.textContent,
                    document.documentElement.dataset.gribbleEngine || ''].join('|')""") {
                    actual = it
                    latch.countDown()
                })
            }
            check(latch.await(10,TimeUnit.SECONDS))
            if (actual == JSONObject.quote("about:blank|null|$body|$engine")) return
            Thread.sleep(125)
        }
        error("Expected opaque $body with $engine, got ${actual.take(220)}")
    }
    fun change(key: String, value: Boolean) {
        ui {
            val prefs = model.settings
            prefs.darkOptions = JSONObject(prefs.darkOptions).put(key,value).toString()
            model.engine.refreshAppearance()
        }
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.darkOptions = defaults.toString()
            model.settings.darkOverrides = "{}"
            model.updateJavaScript(true)
            model.updateForceDark(true)
            model.newTab("",false)
            id = model.activeTabId
            model.openFileHtml(page,"private-name.html")
            val settings = requireNotNull(model.engine.webViewForTab(id)).settings
            check(!settings.allowFileAccess && !settings.allowContentAccess)
        }
        expect("Local text","")
        ui { model.showDarkSettings() }
        findVisible("Jump to section",true)
        findVisible("Site rules",true)
        if (BuildConfig.HAS_RENDERER) {
            findVisible("Recolor PDFs",true)
            waitForIdleSync()
            ui {
                check(!JSONObject(UserSettings(activity).darkOptions).getBoolean("enableForPDF"))
                check(!JSONObject(model.settings.darkOptions).getBoolean("enableForPDF"))
            }
            Thread.sleep(500) // Let the switch finish animating before capture.
            val capture = requireNotNull(uiAutomation.takeScreenshot())
            try {
                activity.cacheDir.resolve("pdf-settings.png").outputStream().use {
                    capture.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
                }
            } finally { capture.recycle() }
        }
        findVisible("Recolor local HTML",true)
        expect("Local text","dynamicTheme")
        findVisible("Jump to section",true)
        findVisible("Light and color",true)
        findVisible("Light palette",true)
        findVisible("  "+defaults.getJSONObject("theme").getString("lightSchemeBackgroundColor"))
        waitForIdleSync()
        findVisible("Palette",true)
        findVisible("Catppuccin",true)
        waitForIdleSync()
        ui {
            val saved = JSONObject(UserSettings(activity).darkOptions)
            val theme = saved.getJSONObject("theme")
            check(saved.getBoolean("enableForFilePages"))
            if (BuildConfig.HAS_RENDERER) check(!saved.getBoolean("enableForPDF"))
            check(theme.getInt("mode")==1 && theme.getString("lightColorScheme")=="Catppuccin")
            check(theme.getString("lightSchemeBackgroundColor")=="#eff1f5")
            check(theme.getString("darkSchemeBackgroundColor")==defaults.getJSONObject("theme").getString("darkSchemeBackgroundColor"))
            model.closePage()
        }
        change("enableForFilePages",false)
        expect("Local text","")
        ui {
            model.settings.darkOptions = JSONObject(model.settings.darkOptions).apply {
                put("enableForFilePages",true)
                getJSONObject("theme").put("engine","cssFilter")
            }.toString()
            model.engine.refreshAppearance()
        }
        expect("Local text","cssFilter")
        ui { model.engine.loadHtml("<body>Blank fixture</body>",id) }
        expect("Blank fixture","")
        ui { model.engine.refreshAppearance() }
        Thread.sleep(400)
        expect("Blank fixture","")
        check(solarCoordinates("91","0")==null && solarCoordinates("0","-181")==null)
        check(solarCoordinates("NaN","0")==null && solarCoordinates("","0")==null)
        val options = JSONObject(AppearancePolicy.defaults)
        options.getJSONObject("automation").put("mode","location").put("enabled",true)
        fun solar(hour: Int): JSONObject {
            val clock = AppearancePolicy.clock(activity, options)
                .put("timezoneOffsetMinutes",0)
                .put("utcMillis",java.time.Instant.parse("2026-03-20T00:00:00Z").toEpochMilli()+hour*3600000L)
            return AppearancePolicy.request("automation",clock)
        }
        check(solar(12).isNull("active"))
        options.put("location",requireNotNull(solarCoordinates("0","0")))
        check(solar(0).getBoolean("active") && !solar(12).getBoolean("active"))
        ui {
            model.settings.darkOptions = options.toString()
            model.showDarkSettings()
        }
        findVisible("Jump to section",true)
        findVisible("Automation",true)
        findVisible("Edit schedule location")
        ui { check(model.scheduleActive != null) }
        val pausedLabel = "Schedule paused. Your saved settings will apply when you enable it."
        findVisible("Enable scheduled appearance",true)
        findVisible(pausedLabel)
        ui {
            val paused = JSONObject(UserSettings(activity).darkOptions)
            check(!paused.getJSONObject("automation").getBoolean("enabled"))
            check(paused.getJSONObject("automation").getString("mode")=="location")
            check(!paused.getJSONObject("location").isNull("latitude"))
            check(model.scheduleActive == null)
        }
        findVisible("Enable scheduled appearance",true)
        val night = AppearancePolicy.request("automation",AppearancePolicy.clock(activity,options)).getBoolean("active")
        findVisible(if (night) "Schedule currently turns recoloring on." else "Schedule currently turns recoloring off.")
        ui { check(model.scheduleActive == night) }
        findVisible("Enable scheduled appearance",true)
        findVisible(pausedLabel)
        findVisible("Clear schedule coordinates",true)
        findVisible("Sunset to sunrise is waiting for both coordinates. No schedule change is applied.")
        ui {
            val saved = JSONObject(UserSettings(activity).darkOptions)
            check(!saved.getJSONObject("automation").getBoolean("enabled"))
            val location = saved.getJSONObject("location")
            check(location.isNull("latitude") && location.isNull("longitude"))
        }
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
