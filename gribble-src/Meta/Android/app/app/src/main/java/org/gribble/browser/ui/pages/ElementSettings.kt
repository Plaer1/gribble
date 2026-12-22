package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel

@Composable
internal fun ElementSettings(model: BrowserModel) {
    val tab = model.activeTab ?: return
    val host = elementHost(tab.url,tab.isPrivate)
    val prefs = model.settings
    Section("Element styles") {
        when {
            tab.isPrivate -> Note(uiText("Element styles are off in no-history tabs."))
            host == null -> Note(uiText("Open a regular HTTPS page to pick elements."))
            else -> {
                Note(uiText("Style parts of %1 even when Dark Reader is off. These styles stay on this device.", host))
                if (tab.native && model.engine.nativeTabs[tab.id]?.ready != true) Note(uiText("Start the Gribble tab to pick an element."))
                else if (!tab.native && !prefs.javaScriptEnabled) Note(uiText("Enable JavaScript in Permissions to pick and apply styles."))
                else if (tab.isLoading) Note(uiText("Wait for the page to finish loading."))
                else {
                    for (mode in ElementMode.entries.filter { it.isStyle }) {
                        TextButton(onClick={
                            model.closePage()
                            model.picking = mode
                        }) { Text(mode.label) }
                        Note(if (mode == ElementMode.Background) uiText("Add a translucent card behind an element.")
                            else uiText("Invert light and dark. On an already dark page, compare the preview with the original before saving."))
                    }
                }
                val rules = prefs.rulesFor(host)
                if (rules.isNotEmpty()) TextButton(onClick={
                    prefs.resetElementStyles(host)
                    model.engine.refreshElementStyles()
                }) { Text(uiText("Reset element styles for this site")) }
                for (rule in rules) {
                    HorizontalDivider()
                    Row {
                        Column(Modifier.weight(1f)) {
                            Text(rule.mode.label)
                            Note(rule.selector)
                        }
                        TextButton(onClick={
                            prefs.changeRule(host,rule,false)
                            model.engine.refreshElementStyles()
                        }) { Text(uiText("Remove")) }
                    }
                }
            }
        }
    }
}
