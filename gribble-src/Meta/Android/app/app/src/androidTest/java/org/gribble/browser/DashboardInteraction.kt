package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.view.MotionEvent
import android.view.ViewConfiguration
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.dashboardInteraction(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.apply {
                resetDashboard()
                background = """{"enabled":false,"pattern":"none"}"""
                favoriteSource = "custom"
                saveLinks(emptyList())
                widgetOrder = "Notes,Clock,Stacks,Blocking"
                wideWidgets = "Blocking"
                showStacks = true
                showNotes = true
                notes = (1..8).joinToString("\n") { "Note line $it" }
            }
            model.library.clearHistory()
            model.library.addHistory("Test favorite","https://visit.invalid/sample")
            model.newTab("",false)
        }
        val notes = findVisible("Hold and drag to move Notes")
        val clock = findVisible("Hold and drag to move Clock")
        if (activity.resources.configuration.screenWidthDp >= 1100) {
            val stacks = findVisible("Hold and drag to move Open stacks")
            val blocking = findVisible("Hold and drag to move Content blocking")
            check(notes.top == clock.top && notes.left < clock.left)
            check(stacks.left == clock.left && stacks.top > clock.top)
            check(blocking.left == clock.left && blocking.top > stacks.top)
        } else {
            check(notes.top < clock.top && notes.left == clock.left)
        }
        findVisible("Customize dashboard",true)
        findVisible("Jump to section",true)
        findVisible("Favorites",true)
        findVisible("Most visited",true)
        findVisible("Test favorite",true)
        findVisible("Added Test favorite to favorites.")
        ui {
            check(UserSettings(activity).customLinks().single().url == "https://visit.invalid/sample")
            model.closePage()
        }
        findVisible("Test favorite")
        findVisible("Options for Notes",true)
        findVisible("Move down",true)
        ui { check(model.settings.widgets.first() == Widget.Clock) }
        waitForIdleSync()
        val from = findVisible("Hold and drag to move Clock")
        val to = findVisible("Hold and drag to move Notes")
        val down = SystemClock.uptimeMillis()
        fun touch(action: Int, fraction: Float) {
            val event = MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,
                from.centerX() + (to.centerX()-from.centerX())*fraction,
                from.centerY() + (to.centerY()-from.centerY())*fraction,0)
            try { sendPointerSync(event) } finally { event.recycle() }
        }
        touch(MotionEvent.ACTION_DOWN,0f)
        Thread.sleep(ViewConfiguration.getLongPressTimeout()+350L)
        for (i in 1..8) touch(MotionEvent.ACTION_MOVE,i/8f)
        touch(MotionEvent.ACTION_UP,1f)
        waitForIdleSync()
        ui { check(model.settings.widgets.first() == Widget.Notes) }
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
