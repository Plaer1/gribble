package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.Process
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.Tile
import org.json.JSONArray

// Paired phases on a disposable emulator. The wrapper preserves and restores the original files.
internal fun Instrumentation.tileProcessChecks(app: Application, phase: String, ui: (() -> Unit) -> Unit) {
    val prefs=UserSettings(app)
    val marker=app.cacheDir.resolve("tile-restart-pid")
    val write=phase=="tile-write"
    if (write) {
        prefs.startup="dashboard"
        prefs.lazyRestore=true
        prefs.restoreGribble=true
        prefs.privateSession=false
        prefs.gribbleByDefault=false
        prefs.dragTiles=false
        prefs.tileTitles=true
        prefs.savedSession=""
        marker.writeText(Process.myPid().toString())
    } else {
        check(marker.readText().toInt()!=Process.myPid())
        check(prefs.startup=="restore" && JSONArray(prefs.savedSession).length()==4)
    }
    val activity=startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model:BrowserModel
    fun await(label:String,condition:()->Boolean) {
        val end=android.os.SystemClock.elapsedRealtime()+30000
        while (android.os.SystemClock.elapsedRealtime()<end) {
            var ready=false
            ui { ready=condition() }
            if (ready) return
            Thread.sleep(100)
        }
        error("Timed out waiting for $label")
    }
    try {
        ui { model=ViewModelProvider(activity)[BrowserModel::class.java] }
        await("activity startup") { model.tabs.isNotEmpty() }
        if (write) ui {
            model.newTab("https://example.com/",false,gribble=true)
            val first=model.activeTabId
            fun web():Int {
                check(model.engine.newTab("https://example.org/",false,true))
                return model.tabs.last().id
            }
            val second=web()
            val third=web()
            check(model.engine.newTab("https://deferred.invalid/",false,true))
            model.tabControls.pin(model.tabs.last().id,true)
            model.tabControls.rename(third,"Focus after restart")
            model.dropTile(second,first,true,drag=false)
            model.dropTile(third,second,false,drag=false)
            model.resizeTile("",.45f)
            model.resizeTile("1",.55f)
            model.selectTab(third)
            model.settings.startup="restore"
            check(model.settings.savedSession.isEmpty())
        }
        await("visible renderers") {
            model.tiledIds.size==3 && model.tabs.singleOrNull { it.native }?.let {
                it.title=="Example Domain" && model.engine.nativeTabs[it.id]?.surface?.isShown==true
            }==true && model.tabs.count { model.engine.webViewForTab(it.id)?.isShown==true && !it.isLoading }==2
        }
        ui {
            val root=model.tiles as Tile.Pairing
            val child=root.second as Tile.Pairing
            check(root.vertical && root.ratio==.45f && !child.vertical && child.ratio==.55f)
            check(model.activeTabId==root.ids.last() && model.tabControls.alias(model.activeTabId)=="Focus after restart")
            check(model.tabs.count { it.url=="https://example.org/" }==2)
            val pin=model.tabs.single { it.url=="https://deferred.invalid/" }
            check(pin.sleeping && pin.id in model.tabControls.pins && model.engine.webViewForTab(pin.id)==null)
        }
        if (!write) {
            Thread.sleep(650)
            val shot=requireNotNull(uiAutomation.takeScreenshot())
            app.cacheDir.resolve("strip-process.png").outputStream().use {
                shot.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
            shot.recycle()
        }
        android.util.Log.i("GribbleCheck","$phase process ${Process.myPid()} focused ${model.activeTabId}")
    } finally {
        ui { activity.finish() }
        await("activity shutdown") { activity.isDestroyed }
        if (write) check(JSONArray(UserSettings(app).savedSession).getJSONObject(0).has("tiling"))
    }
}
