package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.content.res.Configuration
import androidx.lifecycle.ViewModelProvider
import androidx.core.view.allViews
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.scheduleDecision
import org.gribble.browser.engine.scheduleFields
import org.gribble.browser.model.BrowserModel
import java.time.ZonedDateTime
import java.time.format.DateTimeFormatter
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.json.JSONObject

internal fun Instrumentation.liveScheduleChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val options = JSONObject(AppearancePolicy.defaults)
    options.getJSONObject("theme").put("engine","cssFilter")
    val policy = options.getJSONObject("automation").put("mode","system").put("enabled",true)
    val fields = scheduleFields(options)
    check(fields.length()==3 && !fields.has("theme"))
    val noon = ZonedDateTime.parse("2026-03-20T12:00:00Z")
    for (night in listOf(false,true)) {
        val config = Configuration(app.resources.configuration)
        config.uiMode = (config.uiMode and Configuration.UI_MODE_NIGHT_MASK.inv()) or
            (if (night) Configuration.UI_MODE_NIGHT_YES else Configuration.UI_MODE_NIGHT_NO)
        check(scheduleDecision(app.createConfigurationContext(config),fields,noon)==night)
    }
    policy.put("mode","location")
    check(scheduleDecision(app,fields,noon)==null)
    options.getJSONObject("location").put("latitude",0).put("longitude",0)
    check(scheduleDecision(app,fields,noon)==false && scheduleDecision(app,fields,noon.minusHours(12))==true)
    policy.put("mode","time")
    val time = options.getJSONObject("time").put("activation","18:00").put("deactivation","09:00")
    check(scheduleDecision(app,fields,noon)==false && scheduleDecision(app,fields,noon.plusHours(6))==true)
    check(scheduleDecision(app,fields,noon.minusHours(3))==false)
    time.put("deactivation","18:00")
    check(scheduleDecision(app,fields,noon.plusHours(6))==false)
    val activity = startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    var id = 0
    fun expect(active: Boolean) {
        var actual = ""
        repeat(80) {
            val latch = CountDownLatch(1)
            ui {
                if (model.scheduleActive != active) latch.countDown()
                else check(model.engine.devToolsEval(id,"document.documentElement.dataset.gribbleEngine || 'off'") {
                    actual=it
                    latch.countDown()
                })
            }
            check(latch.await(5,TimeUnit.SECONDS))
            if (actual == JSONObject.quote(if (active) "cssFilter" else "off")) return
            Thread.sleep(120)
        }
        error("Schedule expected $active but page reported $actual")
    }
    try {
        ui {
            model=ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.darkOverrides="{}"
            model.settings.darkOptions=options.toString()
            model.updateForceDark(true)
            model.updateJavaScript(true)
            model.newTab("",false,gribble=false)
            id=model.activeTabId
            model.engine.loadHtml("<html><body>Schedule</body></html>",id,"https://schedule.invalid/")
        }
        expect(false)
        val now=ZonedDateTime.now()
        val format=DateTimeFormatter.ofPattern("HH:mm",java.util.Locale.ROOT)
        time.put("activation",now.minusHours(2).format(format)).put("deactivation",now.plusHours(2).format(format))
        ui { model.settings.darkOptions=options.toString() }
        expect(true)
        ui { model.showDarkSettings() }
        findVisible("Jump to section",true)
        findVisible("Current site",true)
        findVisible("Recoloring requested · automation")
        time.put("deactivation",time.getString("activation"))
        ui { model.settings.darkOptions=options.toString() }
        findVisible("Recoloring off · automation")
        expect(false)
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }

    fun capture(name: String) {
        UserSettings(app).apply {
            darkEnabled=false
            darkOptions=options.put("changeBrowserTheme",true).toString()
        }
        val editor=startActivitySync(Intent(app,DesktopSettingsActivity::class.java)
            .putExtra("section","dark").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        try {
            val deadline=android.os.SystemClock.elapsedRealtime()+20000
            var ready=false
            while (!ready && android.os.SystemClock.elapsedRealtime()<deadline) {
                ui { ready=editor.window.decorView.allViews.filterIsInstance<android.widget.Button>().any { it.text=="Find setting ▾" && it.isEnabled } }
                Thread.sleep(200)
            }
            check(ready)
            findVisible("Find setting ▾",true,100)
            findVisible("Dark Reader")
            replaceInput(0,"current schedule")
            findVisible("Current schedule and automation",true)
            Thread.sleep(3200)
            val image=checkNotNull(uiAutomation.takeScreenshot())
            try {
                app.cacheDir.resolve("schedule-$name.png").outputStream().use {
                    image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
                }
            } finally { image.recycle() }
        } finally { ui { editor.finish() }; waitForIdleSync() }
    }
    policy.put("behavior","Scheme")
    capture("draft")
    policy.put("behavior","OnOff")
    time.put("deactivation",ZonedDateTime.now().plusHours(2).format(DateTimeFormatter.ofPattern("HH:mm",java.util.Locale.ROOT)))
    capture("active")
    policy.put("enabled",false)
    capture("paused")
}
