package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.view.accessibility.AccessibilityNodeInfo
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.pages.darkNumber
import org.gribble.browser.ui.pages.scheduleTime
import org.json.JSONObject

internal fun Instrumentation.replaceInput(index: Int, text: String) {
    val automation = uiAutomation
    val edits = mutableListOf<AccessibilityNodeInfo>()
    fun visit(node: AccessibilityNodeInfo) {
        if (node.isEditable) edits.add(node)
        for (i in 0 until node.childCount) node.getChild(i)?.let(::visit)
    }
    waitForIdleSync()
    visit(requireNotNull(automation.rootInActiveWindow))
    check(edits[index].performAction(AccessibilityNodeInfo.ACTION_SET_TEXT,Bundle().apply {
        putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE,text)
    }))
    automation.waitForIdle(300,4000)
    waitForIdleSync()
}

internal fun Instrumentation.darkControlChecks(app: Application, ui: (() -> Unit) -> Unit) {
    check(darkNumber("125,5",0.0,200.0,false)==125.5)
    check(darkNumber(".35",0.0,2.0,false)==0.35)
    check(darkNumber("1.5",1.0,30.0,true)==null)
    for (entry in listOf("201","NaN","1e2","","-1","1.2.3")) check(darkNumber(entry,0.0,200.0,false)==null)
    check(scheduleTime("2359")=="23:59" && scheduleTime("00:00")=="00:00")
    for (entry in listOf("2400","0860","18:3","0:45","")) check(scheduleTime(entry)==null)
    var activity = startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    val original = UserSettings(app).darkOptions
    fun saved() = JSONObject(UserSettings(app).darkOptions)
    fun jump(section: String) {
        findVisible("Jump to section",true)
        findVisible(section,true)
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            val seed = JSONObject(AppearancePolicy.defaults)
            seed.getJSONObject("automation").put("mode","time")
            model.settings.darkOptions = seed.toString()
            model.showDarkSettings()
        }
        jump("Light and color")
        findVisible("Edit Brightness, 100%",true)
        findVisible("Default · 100%")
        replaceInput(0,"125.5")
        findVisible("Apply",true)
        findVisible("Edit Brightness, 125.5%",true)
        check(saved().getJSONObject("theme").getDouble("brightness")==125.5)
        findVisible("Default · 100%",true)
        uiAutomation.waitForIdle(300,4000)
        findVisible("Cancel",true)
        findVisible("Edit Brightness, 125.5%",true)
        findVisible("Default · 100%",true)
        uiAutomation.waitForIdle(300,4000)
        findVisible("Apply",true)
        findVisible("Edit Brightness, 100%")
        jump("Automation")
        findVisible("Edit times · 18:00 – 09:00",true)
        findVisible("Scheduled hours")
        replaceInput(0,"2230")
        replaceInput(1,"06:15")
        findVisible("22:30 to 06:15 the next day")
        val monitor = addMonitor(MainActivity::class.java.name,null,false)
        try {
            ui { activity.recreate() }
            activity = requireNotNull(waitForMonitorWithTimeout(monitor,30000) as? MainActivity)
        } finally { removeMonitor(monitor) }
        findVisible("22:30 to 06:15 the next day")
        check(saved().getJSONObject("time").getString("activation")=="18:00")
        findVisible("Apply times",true)
        findVisible("Edit times · 22:30 – 06:15")
        check(!saved().getJSONObject("automation").getBoolean("enabled"))
        findVisible("Enable scheduled appearance",true)
        waitForIdleSync()
        val options = saved()
        val clock = AppearancePolicy.clock(activity,options)
        check(AppearancePolicy.request("automation",clock.put("localMinutes",1350)).getBoolean("active"))
        check(!AppearancePolicy.request("automation",clock.put("localMinutes",375)).getBoolean("active"))
        findVisible("Edit times · 22:30 – 06:15",true)
        findVisible("Scheduled hours")
        replaceInput(0,"2400")
        findVisible("Cancel",true)
        findVisible("Edit times · 22:30 – 06:15")
    } finally {
        ui { model.settings.darkOptions=original; activity.finish() }
        waitForIdleSync()
    }
}
