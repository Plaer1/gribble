package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

internal fun Instrumentation.sceneChoiceChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val activity=startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    val original = UserSettings(app).background
    val sweep = JSONObject().put("scanRange",30).put("sweepBrightness",100).put("beamWidth",30).put("scanSpeed",250)
    val baseline = JSONObject(original).put("controls",JSONObject().put("clanker-lcars",sweep)).put("pattern","dots")
        .put("intensity",0.9).put("lowMotion",false).put("enabled",true).toString()
    fun click(label: String) { findVisible(label,true) }
    try {
        ui {
            model=ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.background=baseline
            model.open(ChromePage.Settings)
        }
        click("Search settings")
        waitForIdleSync()
        Thread.sleep(650)
        sendStringSync("status sweep")
        click("LCARS")
        click("Adjust preview")
        click("Pattern")
        click("Classic  ▾")
        click("Status Sweep")
        findVisible("Status Sweep  ▾")
        click("Science  ▾")
        click("Tactical")
        findVisible("Tactical  ▾")
        click("Linear  ▾")
        click("Dual")
        findVisible("Dual  ▾")
        // Sample one line through the unobscured scene above the controls.
        fun pixels(): IntArray {
            val frame = requireNotNull(uiAutomation.takeScreenshot())
            return try {
                IntArray(frame.width).also { frame.getPixels(it,0,frame.width,0,frame.height/4,frame.width,1) }
            } finally { frame.recycle() }
        }
        Thread.sleep(650)
        val first = pixels()
        Thread.sleep(800)
        val second = pixels()
        check(first.indices.count { first[it]!=second[it] } > first.size/5) { "Status Sweep remained still" }
        ui { check(model.settings.background==baseline) }
        click("Apply")
        findVisible("Preview background")
        val changed=JSONObject(UserSettings(app).background)
        check(changed.getString("pattern")=="clanker-lcars")
        val data=changed.getJSONObject("controls").getJSONObject("clanker-lcars")
        check(data.getString("visualMode")=="status-sweep")
        check(data.get("mode")==3 && data.get("sweepStyle")==2)
    } finally {
        ui { model.settings.background=original; activity.finish() }
        waitForIdleSync()
    }
}
