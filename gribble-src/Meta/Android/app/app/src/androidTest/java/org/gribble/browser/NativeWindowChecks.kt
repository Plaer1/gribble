package org.gribble.browser

import android.graphics.Bitmap
import android.graphics.Color
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.MotionEvent
import android.view.PixelCopy
import org.gribble.renderercheck.LiveSurface
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

internal data class WindowReport(val url: String,val title: String,val busy: Boolean,val back: Boolean,val window: Int)

internal fun windowFixture(request: String): ByteArray {
    val page = when {
        request.startsWith("GET /window-child ") -> """
            <title>Child</title><style>body{background:#11c040}</style>
            <a href="/window-next">Next</a>
            <button onclick="window.close()">Close</button>"""
        request.startsWith("GET /window-next ") -> """
            <title>Next</title><style>body{background:#2266ff}</style>
            <a href="/window-inner" target="_blank">Nested window</a>"""
        request.startsWith("GET /window-inner ") -> "<title>Nested</title><style>body{background:#11c040}</style>"
        else -> """
            <style>body{background:#eb2020}</style>
            <script>document.title='Opener '+Math.random()</script>
            <a href="/window-child" target="_blank">Open</a>
            <button onclick="if (++this.value==2) document.title+=' tapped twice'" value="0">Tap twice</button>"""
    }
    return """<!doctype html><style>body{margin:0}a,button{display:block;width:100vw;height:50vh;background:none;border:0}</style>$page""".toByteArray()
}

internal fun nativeWindowChecks(view: LiveSurface, origin: String, results: LinkedBlockingQueue<WindowReport>, ui: (() -> Unit) -> Unit) {
    fun expect(path: String, title: String): WindowReport {
        val end = SystemClock.elapsedRealtime()+9000
        var last: WindowReport? = null
        while (SystemClock.elapsedRealtime()<end) {
            val row = results.poll(250,TimeUnit.MILLISECONDS) ?: continue
            last = row
            if (row.busy || row.url != "$origin/$path" || !row.title.startsWith(title)) continue
            android.util.Log.i("GribbleCheck","Window $row")
            return row
        }
        error("Missing $title. Last window $last")
    }
    fun pixels(channel: Int) {
        val frame = Bitmap.createBitmap(100,100,Bitmap.Config.ARGB_8888)
        val done = LinkedBlockingQueue<Int>()
        try {
            repeat(25) {
                SystemClock.sleep(100)
                PixelCopy.request(view,frame,{done.offer(it)},Handler(Looper.getMainLooper()))
                check(done.poll(3,TimeUnit.SECONDS)==PixelCopy.SUCCESS)
                val c=frame.getPixel(15,15)
                val rgb=listOf(Color.red(c),Color.green(c),Color.blue(c))
                if (rgb[channel] > 120 && rgb.filterIndexed { i,_ -> i!=channel }.all { it+40<rgb[channel] }) return
            }
            error("Unexpected pixel ${frame.getPixel(15,15).toUInt().toString(16)} for $channel")
        } finally { frame.recycle() }
    }
    fun tap(y: Float) {
        results.clear()
        ui {
            val now=SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
                val touch=MotionEvent.obtain(now,now,action,view.width*.4f,view.height*y,0)
                try { view.dispatchTouchEvent(touch) } finally { touch.recycle() }
            }
        }
    }
    ui { view.navigate("$origin/window") }
    val opener = expect("window","Opener ")
    check(opener.window==0)
    pixels(0)
    tap(.75f)
    SystemClock.sleep(100)
    tap(.75f)
    expect("window",opener.title+" tapped twice")
    fun open(): Int {
        tap(.25f)
        val child = expect("window-child","Child")
        check(child.window>0 && child.back)
        pixels(1)
        return child.window
    }
    fun returned() {
        check(expect("window",opener.title).window==0)
        pixels(0)
    }
    val first = open()
    tap(.25f)
    check(expect("window-next","Next").window==first)
    pixels(2)
    tap(.25f)
    val nested = expect("window-inner","Nested")
    check(nested.window>0 && nested.window!=first)
    pixels(1)
    results.clear()
    ui { view.closeWindow(nested.window) }
    val resumed = expect("window-next","Next")
    check(resumed.window>0 && resumed.window!=first && resumed.window!=nested.window)
    pixels(2)
    results.clear()
    ui { view.back() }
    check(expect("window-child","Child").window==resumed.window)
    pixels(1)
    results.clear()
    ui { view.back() }
    returned()
    val second = open()
    check(first!=second)
    results.clear()
    ui { view.closeWindow(first) }
    SystemClock.sleep(350)
    pixels(1)
    ui { view.closeWindow(second) }
    returned()
    open()
    tap(.75f)
    returned()
}
