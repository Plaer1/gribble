package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.view.MotionEvent
import android.os.SystemClock
import android.view.accessibility.AccessibilityNodeInfo
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.gribble.browser.ui.pages.canonicalInk
import org.json.JSONObject

private fun Instrumentation.setGreenHue() {
    fun seek(node: AccessibilityNodeInfo): Boolean {
        if (node.contentDescription?.toString()=="Hue" && node.rangeInfo!=null) {
            return node.performAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_SET_PROGRESS.id,
                Bundle().apply { putFloat(AccessibilityNodeInfo.ACTION_ARGUMENT_PROGRESS_VALUE,120f) })
        }
        return (0 until node.childCount).any { index -> node.getChild(index)?.let(::seek)==true }
    }
    check(seek(requireNotNull(uiAutomation.rootInActiveWindow)))
    // Confirm a painted green swatch before pressing Apply, even if accessibility
    // still exposes the old text while the field is unfocused.
    repeat(12) {
        Thread.sleep(150)
        val frame = uiAutomation.takeScreenshot() ?: return@repeat
        try {
            var green = 0
            for (y in frame.height/2 until frame.height step 6)
                for (x in 0 until frame.width/4 step 6)
                    if (frame.getPixel(x,y)==android.graphics.Color.GREEN) green++
            if (green>100) return
        } finally { frame.recycle() }
    }
    error("Hue did not update swatch")
}

internal fun Instrumentation.inkPickerChecks(app: Application, ui: (() -> Unit) -> Unit) {
    check(canonicalInk(" #aBc ")=="#aabbcc")
    check(canonicalInk("00ACFF")=="#00acff")
    for (bad in listOf("#abcd","###","nothex","abc12345","")) check(canonicalInk(bad)==null)
    var activity=startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    val prefs=UserSettings(app)
    val original=prefs.background
    val dark=prefs.darkOptions
    val baseline=JSONObject(original).put("enabled",true).put("pattern","clanker-kene-weave").put("color","#ff0000")
        .put("baseColor","#121827").toString()
    fun saved() = JSONObject(UserSettings(app).darkOptions).getJSONObject("theme")
    fun click(label: String) { findVisible(label,true) }
    try {
        ui {
            model=ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.background=baseline
            model.settings.darkOptions=AppearancePolicy.defaults
            model.open(ChromePage.Settings)
        }
        click("Preview backgrounds")
        click("Adjust preview")
        click("Colors")
        click("Pattern ink")
        findVisible("Hue")
        setGreenHue()
        click("Apply color")
        findVisible("  #00ff00")
        check(UserSettings(app).background==baseline)
        click("Pattern ink")
        click("Choose #a8de53")
        click("Cancel")
        findVisible("  #00ff00")
        click("Pattern ink")
        findVisible("Hex color")
        replaceInput(0,"#zz")
        // Wait for Compose's editable semantics to publish the validation hint.
        val deadline = SystemClock.uptimeMillis()+5000
        while (SystemClock.uptimeMillis()<deadline) {
            Thread.sleep(150)
            uiAutomation.clearCache()
            val nodes=uiAutomation.rootInActiveWindow?.findAccessibilityNodeInfosByText("Enter 3 or 6 hex digits.")
            if (!nodes.isNullOrEmpty()) break
        }
        findVisible("Enter 3 or 6 hex digits.")
        replaceInput(0,"#abc")
        val monitor=addMonitor(MainActivity::class.java.name,null,false)
        try {
            ui { activity.recreate() }
            activity=requireNotNull(waitForMonitorWithTimeout(monitor,30000) as? MainActivity)
        } finally { removeMonitor(monitor) }
        findVisible("#abc")
        click("Apply color")
        findVisible("  #aabbcc")
        check(UserSettings(app).background==baseline)
        click("Apply")
        findVisible("Dark Reader")
        check(JSONObject(UserSettings(app).background).getString("color")=="#aabbcc")
        click("Dark Reader")
        click("Jump to section")
        click("Light and color")
        click("Page text")
        findVisible("Hex color")
        replaceInput(0,"#abcdef")
        click("Apply color")
        findVisible("  #abcdef")
        check(saved().getString("darkSchemeTextColor")=="#abcdef")
        val row=findVisible("Page text")
        val down=SystemClock.uptimeMillis()
        for (step in 0..12) {
            val action=when(step) { 0 -> MotionEvent.ACTION_DOWN; 12 -> MotionEvent.ACTION_UP; else -> MotionEvent.ACTION_MOVE }
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,row.centerX().toFloat(),
                row.centerY()*(1f-step/24f),0)
            try { sendPointerSync(event) } finally { event.recycle() }
            Thread.sleep(if (step==11) 180 else 24)
        }
        uiAutomation.waitForIdle(300,4000)
        click("Selection")
        click("Website default")
        click("Apply color")
        findVisible("  Website default")
        check(saved().getString("selectionColor")=="")
        click("Scrollbar")
        click("Automatic")
        click("Apply color")
        findVisible("  Automatic")
        check(saved().getString("scrollbarColor")=="auto")
        val options=JSONObject(UserSettings(app).darkOptions).put("detectDarkTheme",false)
        val decision=AppearancePolicy.request("evaluate",JSONObject().put("enabled",true)
            .put("url","https://example.com/").put("isTopFrame",true).put("options",options)
            .put("systemDark",false).put("localMinutes",600).put("utcMillis",0).put("timezoneOffsetMinutes",0)
            .put("dataId",AppearancePolicy.data(app).getString("dataId")))
        val css=decision.getString("stylesheet")
        check("scrollbar-color: #b0b0b0 #f1f1f1" in css && "::selection {" !in css)
        click("Scrollbar")
        click("Website default")
        click("Apply color")
        uiAutomation.waitForIdle(350,4000)
        check(saved().getString("scrollbarColor")=="")
        click("Selection")
        click("Automatic")
        click("Apply color")
        findVisible("  Automatic")
        check(saved().getString("selectionColor")=="auto")
    } finally {
        ui {
            model.settings.background=original
            model.settings.darkOptions=dark
            activity.finish()
        }
        waitForIdleSync()
    }
}
