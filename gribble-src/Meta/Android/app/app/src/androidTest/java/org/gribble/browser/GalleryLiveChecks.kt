package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.graphics.Rect
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.accessibility.AccessibilityNodeInfo
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

internal fun Instrumentation.galleryLiveChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    val original = UserSettings(app).background
    val baseline = JSONObject(original).put("pattern","clanker-lcars").put("enabled",false)
        .put("intensity",0.85).put("lowMotion",true).put("controls",JSONObject()).toString()
    lateinit var model: BrowserModel
    fun click(text: String) { findVisible(text,true) }
    fun slider(node: AccessibilityNodeInfo): Rect? {
        if (node.isVisibleToUser && node.rangeInfo != null) return Rect().also { node.getBoundsInScreen(it) }
        for (i in 0 until node.childCount) node.getChild(i)?.let { slider(it) }?.let { return it }
        return null
    }
    fun pixels(name: String): IntArray {
        SystemClock.sleep(800)
        val frame = checkNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("gallery-$name.png").outputStream().use {
                frame.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
            return IntArray(frame.width * (frame.height/4)).also {
                frame.getPixels(it,0,frame.width,0,frame.height/12,frame.width,frame.height/4)
            }
        } finally { frame.recycle() }
    }
    fun drag(held: () -> Unit) {
        waitForIdleSync()
        uiAutomation.clearCache()
        val box = requireNotNull(slider(checkNotNull(uiAutomation.rootInActiveWindow)))
        val down = SystemClock.uptimeMillis()
        fun event(action: Int, fraction: Float) {
            val e=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,box.left+box.width()*fraction,box.exactCenterY(),0)
            e.source=InputDevice.SOURCE_TOUCHSCREEN
            try { sendPointerSync(e) } finally { e.recycle() }
        }
        event(MotionEvent.ACTION_DOWN,.84f)
        try {
            for (i in 7 downTo 0) {
                event(MotionEvent.ACTION_MOVE,i*.1f+.01f)
                SystemClock.sleep(42)
            }
            held()
        } finally { event(MotionEvent.ACTION_UP,.01f) }
    }
    try {
        ui {
            model=ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.background=baseline
            model.open(ChromePage.Settings)
        }
        click("Preview backgrounds")
        findVisible("Preview only · Off")
        click("Adjust preview")
        findVisible("Intensity gain")
        val before = pixels("before")
        drag {
            val after = pixels("held")
            check(before.indices.count { before[it]!=after[it] } > before.size/100) { "Art stayed unchanged during drag" }
            check(UserSettings(app).background==baseline)
        }
        click("Cancel")
        ui { check(model.settings.background==baseline) }
        click("Preview backgrounds")
        click("Next pattern")
        findVisible("Gem drift")
        findVisible("Preview only · Off")
        click("Previous pattern")
        findVisible("LCARS")
        click("Adjust preview")
        click("Pattern")
        findVisible("Speed")
        drag { check(UserSettings(app).background==baseline) }
        click("Apply")
        findVisible("LCARS · Off")
        val saved=JSONObject(UserSettings(app).background)
        check(!saved.getBoolean("enabled") && saved.getDouble("intensity")==0.85)
        check(saved.getJSONObject("controls").getJSONObject("clanker-lcars").getDouble("speedGain")<20)
    } finally {
        ui { model.settings.background=original; activity.finish() }
        waitForIdleSync()
    }
}
