package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.Process
import android.os.SystemClock
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.navigationHistory
import org.gribble.browser.model.BrowserModel
import org.json.JSONArray
import org.json.JSONObject

// Separate instrumentation processes on the disposable AVD.
internal fun Instrumentation.trailProcessChecks(app: Application, phase: String, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    val marker = app.cacheDir.resolve("trail-write-pid")
    val write = phase=="trail-write"
    val a = "https://example.com/"
    val b = "https://example.org/"
    val c = "https://example.com/?step=3"
    fun trail() = JSONArray().put(1).put(JSONArray(listOf(a,b,c)))
    check(navigationHistory(trail(),b)!=null)
    check(navigationHistory(trail(),c)==null)
    check(navigationHistory(trail().put(0,3),b)==null)
    for (bad in listOf("file:///etc","https://user@example.org/","http://example.org/",a+"z".repeat(8200))) {
        val data=trail()
        data.getJSONArray(1).put(0,bad)
        check(navigationHistory(data,b)==null)
    }
    if (write) {
        prefs.startup="dashboard"
        prefs.privateSession=false
        prefs.savedSession=""
        prefs.restoreGribble=true
        prefs.restoreGribbleHistory=false
        marker.writeText(Process.myPid().toString())
    } else {
        check(marker.readText().toInt()!=Process.myPid())
        check(prefs.startup=="restore" && prefs.restoreGribbleHistory)
        val entries=JSONArray(prefs.savedSession)
        check(entries.getJSONObject(0).getJSONArray("navigation").toString()==trail().toString())
        // Add one dormant copy and a mismatched cursor that must fall back to URL-only.
        entries.put(JSONObject().put("gribble",true).put("url",b).put("navigation",trail()))
        entries.put(JSONObject().put("gribble",true).put("url",a).put("navigation",trail()))
        prefs.savedSession=entries.toString()
    }
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    fun await(label: String, test: () -> Boolean) {
        val until = SystemClock.elapsedRealtime()+30000
        while (SystemClock.elapsedRealtime()<until) {
            var ok=false
            ui { ok=test() }
            if (ok) return
            Thread.sleep(120)
        }
        ui { error("$label ${model.tabs} ${model.engine.nativeTab?.problem} ${model.engine.nativeTab?.savedHistory()}") }
    }
    fun page(url: String) {
        await(url) { model.engine.nativeTab?.let { it.ready && !it.loading && it.url==url && it.title=="Example Domain" }==true }
        Thread.sleep(1400)
    }
    try {
        ui { model=ViewModelProvider(activity)[BrowserModel::class.java] }
        await("startup") { model.tabs.isNotEmpty() }
        if (write) {
            ui {
                model.settings.startup="restore"
                model.newTab(a,false,gribble=true)
            }
            page(a)
            ui { model.openUrl(b) }
            page(b)
            ui {
                model.saveSession()
                check(!model.settings.savedSession.contains("navigation"))
                model.updateGribbleHistory(true)
            }
            await("capture existing steps") { model.engine.nativeTab?.savedHistory()?.optInt(0)==1 }
            ui { model.openUrl(c) }
            page(c)
            await("three steps") { model.engine.nativeTab?.savedHistory()?.optInt(0)==2 }
            ui { model.goBack() }
            page(b)
            ui {
                check(model.engine.createNativeTab("https://private.invalid/",true))
                model.saveSession()
                val snapshot=JSONArray(model.settings.savedSession)
                check(snapshot.length()==1 && snapshot.getJSONObject(0).optJSONArray("navigation")?.toString()==trail().toString()) { snapshot }
            }
        } else {
            page(b)
            ui {
                check(model.activeTab!!.canGoBack && model.activeTab!!.canGoForward)
                val inactive = model.engine.regularNativeTabs.filter { it.id!=model.activeTabId }
                check(inactive.size==2 && inactive.all { it.deferred && it.surface==null })
                model.saveSession()
                val rows = JSONArray(model.settings.savedSession)
                check(rows.getJSONObject(1).getJSONArray("navigation").toString()==trail().toString())
                check(!rows.getJSONObject(2).has("navigation"))
                model.goBack()
            }
            page(a)
            ui { model.goForward() }
            page(b)
            ui { model.goForward() }
            page(c)
            ui {
                model.saveSession()
                check(JSONArray(model.settings.savedSession).getJSONObject(0).getJSONArray("navigation").getInt(0)==2)
                model.noteClosedTab(a)
                model.noteClosedTab(c,gribble=true)
                model.removeHistory(a)
                check(model.canReopenClosedTab)
                val filtered = JSONArray(model.settings.savedSession)
                fun expected(index: Int) = JSONArray().put(index).put(JSONArray(listOf(b,c))).toString()
                check(filtered.getJSONObject(0).getJSONArray("navigation").toString()==expected(1))
                check(filtered.getJSONObject(1).getJSONArray("navigation").toString()==expected(0))
                check(!filtered.getJSONObject(2).has("navigation"))
                model.saveSession()
                check(JSONArray(model.settings.savedSession).getJSONObject(1).getJSONArray("navigation").toString()==expected(0))
                model.updateGribbleHistory(false)
                check(!model.settings.savedSession.contains("navigation"))
                model.updateGribbleHistory(true)
            }
            await("re-enable") { model.engine.nativeTab?.savedHistory()!=null }
            ui {
                model.saveSession()
                check(JSONArray(model.settings.savedSession).getJSONObject(0).getJSONArray("navigation").getJSONArray(1).length()==2)
                model.noteClosedTab("https://sub.example.com/")
                model.removeHistory(a,wholeSite=true)
                check(!model.canReopenClosedTab)
                check(model.library.history.none { it.url==c })
                check(JSONArray(model.settings.savedSession).getJSONObject(0).getString("url")==c)
                model.clearHistory(System.currentTimeMillis()-3600000)
                check(!model.settings.savedSession.contains("navigation"))
                model.goBack()
            }
            page(b)
            ui {
                model.saveSession()
                check(!model.settings.savedSession.contains("navigation"))
                model.selectTab(model.tabs.last().id)
            }
            page(a)
            ui {
                check(!model.activeTab!!.canGoBack && !model.activeTab!!.canGoForward)
                model.settings.startup="dashboard"
                model.settings.savedSession=""
                model.updateGribbleHistory(false)
                model.updateGribbleRestore(false)
            }
        }
        android.util.Log.i("GribbleCheck","$phase passed in process ${Process.myPid()}")
    } finally {
        ui { activity.finish() }
        await("shutdown") { activity.isDestroyed }
    }
}
