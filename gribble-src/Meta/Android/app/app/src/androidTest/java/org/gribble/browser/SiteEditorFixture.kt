package org.gribble.browser

import android.app.Instrumentation
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

// Manual fixture. Close Settings after inspecting the native page and document picker.
internal fun Instrumentation.siteEditorFixture(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    ui {
        model = ViewModelProvider(activity)[BrowserModel::class.java]
        val options = JSONObject(AppearancePolicy.defaults)
        options.getJSONObject("theme").put("stylesheet","body { letter-spacing: 1px; }")
        model.settings.darkOptions = options.toString()
        model.settings.darkOverrides = "{}"
        model.settings.allowDataChecks = false
        model.updateForceDark(true)
        model.newTab("",false)
        check(model.engine.loadHtml("<title>Example</title>Offline document",model.activeTabId,
            "https://theme.invalid/sample?test=hidden#fragment"))
    }
    waitForIdleSync()
    Thread.sleep(1500)
    ui {
        check(desktopSite(model.activeTab?.url,false) == "https://theme.invalid")
        model.open(ChromePage.Settings)
    }
    try {
        repeat(240) {
            Thread.sleep(1000)
            var done = false
            ui { done = model.openPage != ChromePage.Settings }
            if (done) return
        }
        error("Close Settings to finish the manual site fixture")
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
