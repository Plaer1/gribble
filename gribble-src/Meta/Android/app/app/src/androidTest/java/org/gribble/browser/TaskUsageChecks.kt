package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.runBlocking
import org.gribble.browser.engine.TaskSampler
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

internal fun Instrumentation.taskUsageChecks(model: BrowserModel, ui: (() -> Unit) -> Unit) {
    val sampler = TaskSampler()
    val fixture = "42 (renderer ) child) S 1 2 3 4 5 6 7 8 9 10 70 30 0 0 0 0 1 0 99 400 32"
    val reading = sampler.parse(fixture,1000)
    check(reading == TaskSampler.Reading(99,100,32,1000))
    val next = reading.copy(time=3000,cpu=150)
    check(next.percent(reading,100)==25 && next.copy(start=100).percent(reading,100)==null)
    runBlocking(Dispatchers.Main) {
        val surface = requireNotNull(model.engine.nativeTab?.surface)
        check(model.loadedTabCount == model.tabs.count { !it.sleeping })
        val first = sampler.sample(surface)
        check(first.processes.all { it.cpu==null })
        delay(600)
        val report = sampler.sample(surface)
        android.util.Log.i("GribbleCheck","Tasks $report")
        check(!report.unavailable)
        check(report.processes.distinctBy { it.pid }.size == report.processes.size)
        for (role in listOf("Android browser","Gribble Hub","Web content","Network"))
            check(report.processes.any { it.name == role && (it.residentMiB ?: 0)>0 && it.cpu != null }) { report }
        check(sampler.sample(null).processes.single().pid==android.os.Process.myPid())
        model.open(ChromePage.TaskManager)
    }
    SystemClock.sleep(3200)
    val image = requireNotNull(uiAutomation.takeScreenshot())
    try {
        targetContext.cacheDir.resolve("tasks-check.png").outputStream().use {
            image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
        }
    } finally { image.recycle() }
    ui {
        check(model.openPage == ChromePage.TaskManager)
        model.closePage()
    }
}
