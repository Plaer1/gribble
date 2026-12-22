package org.gribble.browser.model

import org.gribble.browser.uiText
import org.gribble.browser.data.exemptSites
import org.gribble.browser.engine.ElementMode
import org.gribble.browser.engine.elementHost

internal fun BrowserModel.savePickedFilter(id: Int, address: String, host: String, filter: String) {
    val page = activeTab
    require(page != null && page.id == id && !page.isLoading && page.url == address &&
        picking == ElementMode.Block && elementHost(address,page.isPrivate) == host &&
        contentBlocking && host !in settings.exemptSites() && settings.useMyFilters && settings.cosmeticFilters
    ) { uiText("The page or filter settings changed. Pick again.") }
    // Mirror LibWebView/ContentBlocking/PickedFilter.cpp at the Android storage boundary.
    val prefix = "$host##"
    val selector = filter.removePrefix(prefix)
    require(filter.startsWith(prefix) && filter.toByteArray().size <= 2048 &&
        filter.none { it.code < 32 || it.code == 127 } && selector.isNotBlank() &&
        !selector.startsWith("+js(") && !selector.startsWith("^") &&
        listOf("##","#@#","#?#","#$#","{","}").none { it in selector }
    ) { uiText("Choose a simpler element.") }
    val old = settings.filterRules
    if (old.lineSequence().any { it.trim() == filter }) return
    val next = old + (if (old.isEmpty() || old.endsWith('\n')) "" else "\n") + filter + "\n"
    require(next.length <= 65536) { uiText("My filters is full. Remove a rule and try again.") }
    settings.filterRules = next
    engine.updateViews()
}
