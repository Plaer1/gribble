package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.view.MotionEvent
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.stackDragChecks(activity: MainActivity, model: BrowserModel, ids: List<Int>,
                                            ui: (() -> Unit) -> Unit, capture: (String) -> Unit) {
    val prefs=model.settings
    val controls=model.tabControls
    val density=activity.resources.displayMetrics.density
    val recipes=ids.last()
    val sketches=ids[3]
    fun drag(from:String, to:String, hold:Long, shot:String?=null,cancel:Boolean=false,redirect:String?=null) {
        waitForIdleSync()
        Thread.sleep(500)
        val origin=try { findVisible(from) } catch (error: IllegalStateException) { capture("source-missing"); throw error }
        val dest=findVisible(to)
        val last=redirect?.let { findVisible(it) }
        val down=SystemClock.uptimeMillis()
        val start=origin.left+18*density
        fun send(type:Int,fraction:Float) {
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),type,
                start+(dest.exactCenterX()-start)*fraction,origin.exactCenterY(),0)
            // sendPointerSync waits for frame transactions after every move. On a slow emulator
            // those waits alone can keep the pointer inside the destination past the delay.
            try { ui { activity.dispatchTouchEvent(event) } } finally { event.recycle() }
        }
        send(MotionEvent.ACTION_DOWN,0f)
        var entered=0L
        for (n in 1..8) {
            Thread.sleep(14)
            val x=start+(dest.exactCenterX()-start)*n/8f
            if (entered==0L && x>=dest.left && x<dest.right) entered=SystemClock.uptimeMillis()
            send(MotionEvent.ACTION_MOVE,n/8f)
        }
        Thread.sleep(hold)
        if (shot!=null) capture(shot)
        val end = if (last==null) 1f else (last.exactCenterX()-start)/(dest.exactCenterX()-start)
        if (last!=null) {
            send(MotionEvent.ACTION_MOVE,end)
            Thread.sleep(60)
        }
        if (hold==20L) {
            val elapsed=SystemClock.uptimeMillis()-entered
            android.util.Log.i("GribbleCheck","Early release after $elapsed ms")
            check(entered!=0L && elapsed<prefs.stackDelay.toLong()) { "Missed early release window: $elapsed ms" }
        }
        send(if (cancel) MotionEvent.ACTION_CANCEL else MotionEvent.ACTION_UP,end)
        waitForIdleSync()
    }
    ui {
        prefs.stackDelay="450"
        prefs.dragStacks=true
        prefs.autoNameStack=true
        prefs.maximumTabWidth="110"
        prefs.closeSide="right"
    }
    drag("Tab: Recipes","Tab: Sketches",20)
    ui { check(model.stacks.isEmpty()) { "Early drop grouped tabs" } }
    drag("Tab: Recipes","Tab: Sketches",600,cancel=true)
    ui { check(model.stacks.isEmpty()) { "Cancelled drop grouped tabs" } }
    drag("Tab: Recipes","Tab: Sketches",600,redirect="Tab: Notes")
    ui { check(model.stacks.isEmpty()) { "Delay did not reset on new target" } }
    drag("Tab: Recipes","Tab: Sketches",500,"ready")
    ui {
        check(model.stacks.single().tabCount==2)
        check(controls.namingStack==model.activeTab?.stackId)
    }
    findVisible("Stack name")
    capture("naming")
    sendStringSync("Lunch")
    findVisible("Done",true)
    ui {
        check(model.stacks.single().name=="Lunch")
        prefs.stackPresentation="compact"
        model.selectTab(ids.first())
    }
    drag("Tab: Reading","Stack: Lunch",700)
    ui {
        check(model.stacks.single().tabCount==3 && controls.namingStack==null)
        model.closeStack(model.stacks.single().id,true)
        prefs.stackPresentation="accordion"
        model.selectTab(recipes)
        prefs.dragStacks=false
    }
    drag("Tab: Recipes","Tab: Sketches",600)
    ui {
        check(model.stacks.isEmpty())
        prefs.dragStacks=true
        controls.pin(sketches,true)
        model.selectTab(sketches)
    }
    drag("Tab: Reading","Tab: Sketches, Pinned",650)
    ui {
        check(model.stacks.isEmpty())
        controls.pin(sketches,false)
        model.selectTab(recipes)
        val background=model.moveTabToNewStack(sketches)
        check(controls.namingStack==null)
        model.closeStack(background,true)
        prefs.multiSelect=true
        controls.toggle(recipes)
        controls.toggle(sketches)
        controls.groupSelected()
        check(controls.namingStack==model.stacks.single().id)
    }
    findVisible("Cancel",true)
    ui {
        check(controls.namingStack==null && model.stacks.single().tabCount==2)
        prefs.autoNameStack=false
        model.closeStack(model.stacks.single().id,true)
        val manual=model.moveTabToNewStack(recipes)
        check(controls.namingStack==null)
        model.closeStack(manual,true)
        prefs.maximumTabWidth="172"
    }
}
