package org.gribble.browser

import android.app.Instrumentation
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.unreadChecks(model: BrowserModel, reading: Int, maps: Int,
                                         ui: (() -> Unit) -> Unit, capture: (String) -> Unit) {
    fun changeTitle(title: String) {
        ui { check(model.engine.devToolsEval(maps,"document.title='$title'") {}) }
        repeat(60) {
            var updated = false
            ui { updated = model.tabs.single { it.id == maps }.title == title }
            if (updated) return
            Thread.sleep(100)
        }
        error("Title was not updated to $title")
    }
    ui {
        model.settings.showUnread = true
        model.settings.detectTabTitles = true
        check(!model.showsUnread(maps))
    }
    changeTitle("Updates")
    findVisible("Tab: Updates, Unread")
    // Center the following tab so the trailing edge of Updates is on screen.
    ui { model.selectTab(model.tabs.first { it.title == "Notes" }.id) }
    waitForIdleSync()
    val markerTab = findVisible("Tab: Updates, Unread")
    check(markerTab.right < model.getApplication<android.app.Application>().resources.displayMetrics.widthPixels)
    for (style in listOf("dot","corner","underline")) {
        ui { model.settings.unreadStyle = style }
        capture("unread-$style")
    }
    ui {
        model.selectTab(reading)
        model.settings.showUnread = false
        check(!model.showsUnread(maps))
        model.settings.showUnread = true
        check(model.showsUnread(maps))
        model.selectTab(maps)
        check(!model.showsUnread(maps))
        model.selectTab(reading)
        model.settings.detectTabTitles = false
    }
    changeTitle("Maps")
    ui {
        check(!model.showsUnread(maps))
        model.settings.detectTabTitles = true
        model.settings.unreadStyle = "dot"
        val background = checkNotNull(model.openSelectionTab(reading,true))
        check(model.showsUnread(background))
        model.openInSplit(background)
        check(!model.showsUnread(background))
        model.closeSplit()
        model.closeTab(background)
        check(!model.showsUnread(background))
    }
}
