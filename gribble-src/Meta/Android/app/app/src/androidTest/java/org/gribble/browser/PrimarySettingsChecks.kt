package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

internal fun Instrumentation.primarySettingsChecks(app: Application, ui: (() -> Unit) -> Unit) {
    UserSettings(app).startup = "dashboard"
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
    fun await(label: String, predicate: () -> Boolean) {
        val end = SystemClock.elapsedRealtime()+15000
        while (SystemClock.elapsedRealtime()<end) {
            var done=false
            ui { done=predicate() }
            if (done) return
            Thread.sleep(100)
        }
        error(label)
    }
    fun visit(section: String, apply: Boolean = false, nested: Boolean = false, launch: () -> Unit) {
        val monitor = addMonitor(DesktopSettingsActivity::class.java.name,null,false)
        val editor = try {
            launch()
            checkNotNull(waitForMonitorWithTimeout(monitor,15000) as? DesktopSettingsActivity)
        } finally { removeMonitor(monitor) }
        try {
            check(editor.intent.getStringExtra("section")==section)
            check(editor.intent.getStringExtra("siteOrigin")==null)
            findVisible("Find setting ▾",attempts=130)
            findVisible(if (apply) "APPLY" else "CANCEL",true)
            await("editor exit $section") { editor.isDestroyed && activity.hasWindowFocus() }
            await("return $section") { model.openPage == if (nested) ChromePage.Settings else ChromePage.None }
            waitForIdleSync()
            android.util.Log.i("GribbleCheck","Primary settings $section apply=$apply nested=$nested passed")
        } finally { ui { editor.finish() } }
    }
    try {
        await("dashboard") { model.tabs.isNotEmpty() }
        val tab=model.activeTabId
        ui {
            check(model.submitQuery("about:downloads",address=true))
            check(model.openPage == ChromePage.Downloads && model.activeTabId == tab)
            model.closePage()
        }
        visit("appearance") {
            ui { model.showMenu=true }
            findVisible("Quick settings")
            findVisible("Settings",true)
        }
        visit("appearance",apply=true) { findVisible("Settings",true) }
        check(model.activeTabId==tab)
        visit("dark") { ui { check(model.submitQuery("about:settings#force-dark-controls",address=true)) } }
        ui { model.showMenu=true }
        findVisible("Quick settings",true)
        findVisible("Recolor websites")
        findVisible("Appearance",true)
        findVisible("Jump to section",true)
        visit("appearance",nested=true) { findVisible("Open in full settings",true) }
        findVisible("Jump to section")
        check(model.activeTabId==tab)
        check(desktopSite("https://private.invalid/path",true)==null)
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
