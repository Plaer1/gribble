package org.gribble.browser

import android.content.Context
import org.gribble.browser.ui.pages.applyLocalFix
import org.gribble.browser.ui.pages.fixCategories
import org.json.JSONObject
import kotlinx.coroutines.*
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.Compatibility
import org.gribble.browser.model.CompatibilityUpdates
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

internal fun compatibilityUpdateChecks(context: Context, ui: (() -> Unit) -> Unit) {
    val original = JSONObject(AppearancePolicy.defaults)
    val copy = original.toString()
    var edited = original
    for ((key,category) in fixCategories) {
        edited = applyLocalFix(edited,key,category.example)
    }
    for ((key,category) in fixCategories)
        check(edited.getJSONObject("localFixes").getString(key)==category.example)
    check(runCatching { applyLocalFix(edited,"dynamic","example.org\n\nCSS\np { color: red;") }.isFailure)
    check(original.toString()==copy)
    val installed = AppearancePolicy.data(context)
    val sha = installed.getString("revision")
    val metadata = """{"object":{"type":"commit","sha":"$sha"}}"""
    var reads = 0
    val current = Compatibility.download(sha,{}) { _,_ ->
        reads++
        metadata.toByteArray()
    }
    check(current == null && reads == 1)
    check(runCatching {
        Compatibility.download(sha,{}) { _,_ -> metadata.replace("commit","tree").toByteArray() }
    }.isFailure)
    val before = requireNotNull(Compatibility.read(context)).toString()
    val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    val prefs = UserSettings(context)
    val calls = AtomicInteger()
    val entered = CountDownLatch(1)
    val resume = CountDownLatch(1)
    val refreshes = AtomicInteger()
    val checks = CompatibilityUpdates(context,prefs,scope,{ refreshes.incrementAndGet() }) { _,step ->
        when (calls.incrementAndGet()) {
            1 -> {
                entered.countDown()
                check(resume.await(10,TimeUnit.SECONDS))
                step(1)
                error("Paused download continued")
            }
            2 -> throw java.net.UnknownHostException()
            else -> installed
        }
    }
    fun idle() = runBlocking {
        withTimeout(5000) {
            while (withContext(Dispatchers.Main) { checks.busy }) delay(20)
        }
    }
    try {
        ui {
            prefs.dataCheck = "0"
            prefs.dataSuccess = "123"
            prefs.automaticConnections = true
            prefs.allowDataChecks = false
            checks.automatic(7)
            check(!checks.busy)
            prefs.allowDataChecks = true
            prefs.dataCheck = System.currentTimeMillis().toString()
            checks.automatic(7)
            check(!checks.busy)
            prefs.dataCheck = "0"
            checks.automatic(7)
            checks.check()
            checks.restore()
            check(checks.busy)
        }
        check(entered.await(5,TimeUnit.SECONDS))
        ui {
            prefs.automaticConnections = false
            checks.automatic(7)
        }
        resume.countDown()
        idle()
        check(calls.get()==1 && checks.status.contains("paused"))
        ui { checks.check() }
        idle()
        check(checks.status.contains("Cannot reach GitHub") && prefs.dataSuccess=="123")
        check(Compatibility.read(context).toString()==before && AppearancePolicy.data(context) === installed)
        ui { checks.check() }
        idle()
        check(checks.status.contains("up to date") && prefs.dataSuccess.toLong() > 123)
        check(refreshes.get()==0 && calls.get()==3)
        ui { checks.restore() }
        idle()
        check(refreshes.get()==1 && checks.generation==1 && Compatibility.read(context)==null)
        check(prefs.dataSuccess=="0")
    } finally {
        scope.cancel()
        resume.countDown()
    }
}
