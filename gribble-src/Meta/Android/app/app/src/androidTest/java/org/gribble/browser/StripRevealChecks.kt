package org.gribble.browser

import android.app.Instrumentation
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.stripRevealChecks(activity: MainActivity, model: BrowserModel,
    ids: List<Int>, ui: (() -> Unit) -> Unit, capture: (String) -> Unit) {
    val prefs=model.settings
    val density=activity.resources.displayMetrics.density
    val extra=mutableListOf<Int>()
    val first=ids.first()
    val last=ids.last()
    ui {
        prefs.maximumTabWidth="144"
        prefs.activeMinimum="144"
        if (activity.resources.configuration.screenWidthDp>=834) repeat(12) {
            check(model.engine.newTab("",false,true))
            val id=model.tabs.last().id
            extra.add(id)
            model.engine.placeAfter(id,first)
        }
    }
    repeat(8) { pass ->
        var group=0
        ui {
            group=model.createStack("Reveal $pass")
            for (tab in listOf(first,ids[3],last)) model.assignTabToStack(tab,group)
            prefs.stackPresentation="compact"
            model.selectTab(first)
        }
        waitForIdleSync()
        findVisible("Stack: Reveal $pass")
        ui {
            model.closeStack(group,true)
            prefs.stackPresentation="accordion"
            model.selectTab(last)
        }
        waitForIdleSync()
        Thread.sleep(300)
        try {
            val selected=findVisible("Tab: Recipes")
            check(selected.width()>=144*density-1) { "Clipped selected tab $selected at $density" }
            if (pass==7) capture("reveal")
        } catch (error: IllegalStateException) {
            capture("reveal-missed")
            throw error
        }
    }
    ui {
        extra.forEach { model.engine.closeTab(it) }
        prefs.maximumTabWidth="172"
        prefs.activeMinimum="60"
    }
}
