package org.gribble.browser

import android.app.Instrumentation
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.stackModeChecks(activity: MainActivity, model: BrowserModel, ids: List<Int>,
                                            ui: (() -> Unit) -> Unit, capture: (String) -> Unit) {
    val group = "Stack: Kitchen"
    val recipes = ids.last()
    val reading = ids.first()
    var stack = 0
    ui {
        stack = model.createStack("Kitchen",2)
        model.assignTabToStack(reading,stack)
        model.assignTabToStack(recipes,stack)
        model.setStackCollapsed(stack,true)
        model.settings.stackPresentation="two-level"
    }
    capture("two-level")
    val top = findVisible(group)
    val child = findVisible("Tab: Recipes")
    check(child.top >= top.bottom) { "Expected separate rows: $top $child" }
    findVisible("Tab: Reading",true)
    ui {
        check(model.activeTabId == reading)
        model.settings.stackPresentation="compact"
        model.selectTab(model.tabControls.strip.first { it.stackId == 0 }.id)
    }
    check(UserSettings(activity).stackPresentation=="compact")
    waitForIdleSync()
    Thread.sleep(500)
    findVisible(group,true)
    ui { check(model.activeTabId == reading) }
    capture("compact")
    findVisible(group,true)
    findVisible("Dismiss stack")
    capture("members")
    val previousMulti = model.settings.multiSelect
    ui {
        model.settings.multiSelect=true
        model.tabControls.toggle(reading)
    }
    waitForIdleSync()
    findVisible("Tab: Recipes",true)
    ui {
        check(model.tabControls.selection == setOf(reading,recipes))
        model.tabControls.clearSelection()
        model.settings.multiSelect=previousMulti
        model.settings.inlineTabAddress=true
        model.tabControls.doubleTap(recipes)
    }
    findVisible("Edit tab address")
    findVisible("Cancel tab address",true)
    ui {
        check(model.tabControls.editingAddress == null)
        model.settings.inlineTabAddress=false
    }
    findVisible("Tab: Reading",true)
    ui { check(model.activeTabId == reading) }
    findVisible(group,true)
    findVisible("Dismiss stack")
    findVisible("Tab: Recipes",true)
    ui {
        check(model.activeTabId == recipes)
        check(model.stacks.single { it.id==stack }.collapsed)
        model.settings.stackPresentation="accordion"
    }
    capture("accordion")
    findVisible(group,true)
    ui {
        check(!model.stacks.single { it.id==stack }.collapsed)
        model.closeStack(stack,true)
        check(model.tabs.any { it.id==reading && it.stackId==0 })
        model.selectTab(recipes)
    }
}
