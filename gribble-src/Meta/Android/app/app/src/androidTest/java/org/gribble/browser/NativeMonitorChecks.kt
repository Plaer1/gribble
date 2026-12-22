package org.gribble.browser

import android.os.SystemClock
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import org.gribble.browser.ui.shared.GribbleSample
import org.gribble.renderercheck.LiveSurface

internal val transferBody = ByteArray(65536) { 65 }
internal val monitorPage = """<!doctype html><title>Transfer</title><body>Gribble
    <script>
    let i=0;
    const animation=setInterval(()=>{
        document.body.textContent='Frame '+(++i);
        if(i>140) clearInterval(animation);
    },50);
    let sent=0;
    const timer=setInterval(()=>{
        fetch('/transfer',{method:'POST',body:'a'.repeat(16384)}).then(r=>r.text());
        if(++sent>=16) clearInterval(timer);
    },300);
    </script>""".toByteArray()

internal fun nativeMonitorChecks(view: LiveSurface, origin: String, ui: (() -> Unit) -> Unit) {
    val results = LinkedBlockingQueue<GribbleSample>()
    var ticket = 0
    var stale = false
    ui {
        val old = view.monitorPerformance { stale = true }
        ticket = view.monitorPerformance { results.offer(GribbleSample.parse(it)) }
        check(ticket > 0 && old != ticket)
        view.stopMonitoring(old)
        view.navigate("$origin/monitor")
    }
    val samples = mutableListOf<GribbleSample>()
    val until = SystemClock.elapsedRealtime()+9000
    while (SystemClock.elapsedRealtime()<until) {
        val next = results.poll(2,TimeUnit.SECONDS) ?: break
        samples.add(next)
        android.util.Log.i("GribbleCheck","Performance $next")
        if (samples.size >= 4 && samples.any { it.down!="0 B" && it.up!="0 B" } &&
            samples.any { (it.fps ?: 0)>0 && (it.cpu ?: 0)>0 }) break
    }
    ui { view.stopMonitoring(ticket); results.clear() }
    check(!stale && results.poll(1100,TimeUnit.MILLISECONDS)==null)
    check(samples.any { it.memory!="—" && it.peak!="—" && it.history.isNotEmpty() && (it.cpu ?: 0)>0 })
    check(samples.any { it.down!="0 B" && it.up!="0 B" })
    check(samples.any { (it.fps ?: 0)>0 })
}
