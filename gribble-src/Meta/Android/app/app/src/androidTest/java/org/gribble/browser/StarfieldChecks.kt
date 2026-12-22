package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

internal fun Instrumentation.starfieldChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val activity=startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    val original = UserSettings(app).background
    val stars = JSONObject().put("headStyle","emoji").put("tunnelBackground","grid")
    val baseline = JSONObject(original).put("controls",JSONObject().put("clanker-starfield",stars)).put("pattern","dots")
        .put("intensity",0.9).put("size",1.0).put("lowMotion",false).put("enabled",true).toString()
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
        fun capture(name: String): IntArray {
            Thread.sleep(950)
            val frame = requireNotNull(uiAutomation.takeScreenshot())
            try {
                app.cacheDir.resolve("starfield-$name.png").outputStream().use {
                    frame.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
                }
                val height=frame.height/3
                return IntArray(frame.width*height).also { frame.getPixels(it,0,frame.width,0,frame.height/8,frame.width,height) }
            } finally { frame.recycle() }
        }
        sendStringSync("starfield")
        click("Starfield")
        findVisible("Adjust preview")
        Thread.sleep(4500)
        val a=capture("parallel")
        val b=capture("motion")
        check(a.indices.count { a[it]!=b[it] }>a.size/1000) { "Starfield remained still" }
        click("Adjust preview")
        click("Pattern")
        click("Parallel streaks  ▾")
        click("Perspective")
        findVisible("Perspective  ▾")
        capture("controls")
        click("Adjust preview")
        capture("perspective")
        ui { check(model.settings.background==baseline) }
        click("Apply")
        findVisible("Preview background")
        val changed=JSONObject(UserSettings(app).background)
        check(changed.getString("pattern")=="clanker-starfield")
        check(changed.getJSONObject("controls").getJSONObject("clanker-starfield").getString("projection")=="perspective")
    } finally {
        ui { model.settings.background=original; activity.finish() }
        waitForIdleSync()
    }
}
