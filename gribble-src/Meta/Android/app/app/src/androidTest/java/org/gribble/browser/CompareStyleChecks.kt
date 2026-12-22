package org.gribble.browser

import android.app.Instrumentation
import android.graphics.Bitmap
import android.graphics.Color
import android.os.SystemClock
import android.view.MotionEvent
import org.gribble.browser.engine.ElementMode
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.compareStyleChecks(model: BrowserModel, ui: (() -> Unit) -> Unit) {
    val view = requireNotNull(model.engine.nativeTab?.surface)
    fun capture(name: String): Int {
        SystemClock.sleep(650)
        val pos = IntArray(2)
        ui { view.getLocationOnScreen(pos) }
        val frame = requireNotNull(uiAutomation.takeScreenshot())
        try {
            targetContext.cacheDir.resolve("compare-$name.png").outputStream().use {
                frame.compress(Bitmap.CompressFormat.PNG,100,it)
            }
            var white = 0
            for (y in pos[1]+10 until minOf(frame.height,pos[1]+view.height)-10 step 2)
                for (x in pos[0]+10 until minOf(frame.width,pos[0]+view.width)-10 step 2) {
                    val c = frame.getPixel(x,y)
                    if (Color.green(c) > 175 && Color.red(c) > 175) white++
                }
            android.util.Log.i("GribbleCheck","Compare $name $white")
            return white
        } finally { frame.recycle() }
    }
    fun click(text: String) { findVisible(text,click=true) }
    capture("before")
    ui { model.picking = ElementMode.Invert }
    findVisible("Cancel")
    SystemClock.sleep(600)
    ui {
        val now = SystemClock.uptimeMillis()
        for (action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
            val touch = MotionEvent.obtain(now,now,action,view.width*.5f,view.height*.42f,0)
            try { view.dispatchTouchEvent(touch) } finally { touch.recycle() }
        }
    }
    findVisible("Preview style")
    val inverted = capture("inverted")
    click("Preview style")
    val original = capture("original")
    val save = findVisible("Save")
    val time = SystemClock.uptimeMillis()
    for (action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
        val tap = MotionEvent.obtain(time,SystemClock.uptimeMillis(),action,save.exactCenterX(),save.exactCenterY(),0)
        tap.source = android.view.InputDevice.SOURCE_TOUCHSCREEN
        try { sendPointerSync(tap) } finally { tap.recycle() }
    }
    waitForIdleSync()
    ui { check(model.picking == ElementMode.Invert && model.settings.elementStyles == "{}") }
    click("Preview style")
    val again = capture("again")
    findVisible("Save")
    click("Cancel")
    val restored = capture("restored")
    check(original > inverted+100 && original > again+100 && restored > again+100)
    ui { check(model.picking == null && model.settings.elementStyles == "{}") }
}
