package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

internal fun Instrumentation.appearanceOverviewChecks(app: Application, ui: (() -> Unit) -> Unit) {
    app.getSharedPreferences("gribble_settings",0).edit().putString("startup","dashboard").commit()
    var activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    var original = ""
    var enabled = false
    var baseline = ""
    ui {
        model = ViewModelProvider(activity)[BrowserModel::class.java]
        original = model.settings.background
        baseline = JSONObject(original).put("pattern","clanker-emoji-drift").put("enabled",false).toString()
        model.settings.background = baseline
        enabled = model.settings.darkEnabled
        model.open(ChromePage.Settings)
    }
    try {
        findVisible("Recolor websites",true)
        ui { check(model.settings.darkEnabled != enabled) }
        findVisible("Dark Reader",true)
        findVisible("Recolor websites")
        ui { activity.onBackPressedDispatcher.onBackPressed() }
        findVisible("Preview backgrounds",true)
        findVisible("Choose pattern",true)
        findVisible("Dots",true)
        findVisible("Cancel",true)
        ui { check(model.settings.background == baseline) }
        findVisible("Search settings",true)
        waitForIdleSync()
        Thread.sleep(650)
        sendStringSync("matrix")
        findVisible("Matrix rain",true)
        findVisible("Matrix rain")
        findVisible("Adjust preview",true)
        findVisible("Motion")
        val monitor = addMonitor(MainActivity::class.java.name,null,false)
        try {
            ui { activity.recreate() }
            activity = requireNotNull(waitForMonitorWithTimeout(monitor,30000) as? MainActivity)
        } finally { removeMonitor(monitor) }
        findVisible("Motion")
        findVisible("Matrix rain")
        ui { check(model.settings.background == baseline) }
        findVisible("Preview only · Off")
        findVisible("Show pattern",true)
        findVisible("Apply",true)
        findVisible("Preview background")
        ui {
            val scene = JSONObject(model.settings.background)
            check(scene.getString("pattern") == "clanker-matrix-rain" && scene.getBoolean("enabled"))
            activity.onBackPressedDispatcher.onBackPressed()
        }
        findVisible("Browser background",true)
        findVisible("Show pattern")
        findVisible("Matrix rain  ▾")
    } finally {
        ui {
            model.settings.background = original
            model.updateForceDark(enabled)
            activity.finish()
        }
        waitForIdleSync()
    }
}
