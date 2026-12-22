package org.gribble.browser

import org.gribble.browser.model.BrowserModel

internal fun pageFindChecks(model: BrowserModel, ui: (() -> Unit) -> Unit, await: (String, () -> Boolean) -> Unit) {
    val bar = model.pageFind
    ui {
        model.beginFind()
        check(bar.visible)
        bar.edit("PERMISSION")
    }
    await("native search") { (bar.count ?: 0) > 0 }
    ui { bar.toggleCase() }
    await("case-sensitive search") { bar.count == 0 }
    ui {
        check(!bar.canMove)
        bar.edit("permission")
    }
    await("lowercase") { bar.canMove }
    ui {
        bar.edit("absent123456")
        bar.edit("is")
    }
    await("latest search") { (bar.count ?: 0) > 1 }
    var first = 0
    ui { first = bar.index; bar.move(true) }
    await("next") { bar.index == (first + 1) % bar.count!! }
    ui { bar.move(false) }
    await("previous") { bar.index == first }
    ui {
        bar.edit("")
        check(!bar.canMove && bar.count == null)
        bar.edit("example")
        model.newTab("")
        check(!bar.visible && bar.query.isEmpty() && !bar.matchCase)
        check(model.engine.loadLocalHtml("<p>Gribble alpha Gribble beta Gribble</p>",model.activeTabId))
    }
    await("WebView loaded") { !model.isLoading && bar.available }
    ui { model.beginFind(); bar.edit("gribble") }
    await("WebView count") { bar.count == 3 }
    ui { first = bar.index; bar.move(false) }
    await("WebView previous") { bar.index == (first + 2) % 3 }
    ui { bar.move(true) }
    await("WebView next") { bar.index == first }
    ui { bar.edit("nonexistent12345") }
    await("WebView no matches") { bar.count == 0 && !bar.canMove }
    ui {
        model.endFind()
        check(!bar.visible && bar.query.isEmpty() && bar.count == null)
    }
}
