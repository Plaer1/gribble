package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.previewChecks(activity: MainActivity, model: BrowserModel, ids: List<Int>,
                                            ui: (() -> Unit) -> Unit, capture: (String) -> Unit) {
    val prefs=model.settings
    val recipes=ids.last()
    val sketches=ids[3]
    ui {
        prefs.limitTabWidth=false
        prefs.activeMinimum="225"
        prefs.hoverPreview=true
        prefs.previewMemory=true
        prefs.wheelSwitch=false
        prefs.cycleOrder="tab-order"
        prefs.closeButtons="never"
    }
    waitForIdleSync()
    Thread.sleep(500)
    findVisible("Tab menu for Recipes",true)
    findVisible("Preview tab",true)
    findVisible("Memory estimate unavailable")
    capture("touch-preview")
    findVisible("Dismiss preview",true)
    ui { check(model.tabControls.previewing==null) }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_HOVER_ENTER)
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_HOVER_MOVE)
    capture("hover")
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_HOVER_EXIT)
    capture("exit")
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,1f)
    ui { check(model.activeTabId==recipes) }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,1f,KeyEvent.META_ALT_ON)
    ui { check(model.activeTabId==sketches) { "Alt wheel: ${model.activeTabId}, expected $sketches" } }
    previewPointer(activity,ui,"Sketches",MotionEvent.ACTION_SCROLL,-1f,buttons=MotionEvent.BUTTON_SECONDARY)
    ui { check(model.activeTabId==recipes); prefs.wheelSwitch=true }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,1f,KeyEvent.META_SHIFT_ON)
    ui { check(model.activeTabId==recipes) }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,0.5f)
    ui { check(model.activeTabId==recipes) }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,0.5f)
    ui { check(model.activeTabId==sketches) }
    previewPointer(activity,ui,"Sketches",MotionEvent.ACTION_SCROLL,-1f)
    ui { check(model.activeTabId==recipes) }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,-1f)
    ui {
        check(model.activeTabId==model.tabControls.strip.first().id)
        model.newTab("",true)
        model.tabControls.previewing=model.activeTabId
    }
    findVisible("Preview hidden for private tabs")
    capture("private-preview")
    findVisible("Dismiss preview",true)
    ui {
        model.closeTab(model.activeTabId)
        model.selectTab(recipes)
        prefs.limitTabWidth=true
        prefs.activeMinimum="100"
        prefs.closeButtons="selected-or-hover"
        prefs.wheelSwitch=false
        prefs.previewMemory=false
    }
}

private fun Instrumentation.previewPointer(activity: MainActivity, ui: (() -> Unit) -> Unit, label: String, action: Int, amount:Float=0f, keys:Int=0, buttons:Int=0) {
    waitForIdleSync()
    Thread.sleep(130)
    val box=findVisible("Tab: $label")
    val point=MotionEvent.PointerCoords().apply {
        x=box.exactCenterX()
        y=box.exactCenterY()
        setAxisValue(MotionEvent.AXIS_VSCROLL,amount)
    }
    val properties=MotionEvent.PointerProperties().apply { id=0; toolType=MotionEvent.TOOL_TYPE_MOUSE }
    val time=SystemClock.uptimeMillis()
    val event=MotionEvent.obtain(time,time,action,1,arrayOf(properties),arrayOf(point),
        keys,buttons,1f,1f,1,0,InputDevice.SOURCE_MOUSE,0)
    try { ui { activity.dispatchGenericMotionEvent(event) } } finally { event.recycle() }
    waitForIdleSync()
}

internal fun Instrumentation.railPreviewChecks(activity: MainActivity,model: BrowserModel, ids: List<Int>,
                                              ui: (() -> Unit) -> Unit, capture: (String) -> Unit) {
    ui { model.settings.wheelSwitch=true }
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_HOVER_ENTER)
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_HOVER_MOVE)
    capture("rail-hover")
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_HOVER_EXIT)
    previewPointer(activity,ui,"Recipes",MotionEvent.ACTION_SCROLL,1f)
    ui {
        check(model.activeTabId==ids[3])
        model.settings.wheelSwitch=false
        model.selectTab(ids.last())
    }
}
