package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import org.gribble.browser.data.UserSettings
import org.json.JSONObject

internal fun Instrumentation.patternFinderChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    val original = prefs.background
    val seed = JSONObject(original).put("pattern","clanker-lcars").put("enabled",false)
        .put("intensity",0.85).put("controls",JSONObject()).toString()
    prefs.background = seed
    try {
        val editor = startActivitySync(Intent(app, DesktopSettingsActivity::class.java)
            .putExtra("section","dark").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        try {
            findVisible("Find setting ▾",true,120)
            findVisible("Dark Reader")
            replaceInput(0,"kaleidoscope")
            findVisible("Starfield",true)
            Thread.sleep(3000)
            fun capture(name: String) {
                val frame = checkNotNull(uiAutomation.takeScreenshot())
                try {
                    app.cacheDir.resolve("trial-$name.png").outputStream().use {
                        frame.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
                    }
                } finally { frame.recycle() }
            }
            capture("stars")
            findVisible("Find setting ▾",true)
            findVisible("Dark Reader")
            replaceInput(0,"status sweep")
            findVisible("LCARS",true)
            Thread.sleep(2500)
            capture("original")
            findVisible("APPLY",true)
            val deadline = android.os.SystemClock.elapsedRealtime() + 10000
            while (!editor.isDestroyed && android.os.SystemClock.elapsedRealtime() < deadline) Thread.sleep(100)
            check(editor.isDestroyed)
            val scene = JSONObject(app.desktopDraftFile().readText()).getJSONObject("appearance").getJSONObject("newTabBackground")
            check(scene.getString("pattern")=="clanker-lcars" && !scene.getBoolean("enabled"))
        } finally {
            ui { editor.finish() }
            waitForIdleSync()
        }
    } finally { prefs.background = original }
}
