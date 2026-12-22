package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.material3.*
import androidx.compose.runtime.*
import org.gribble.browser.data.appearanceHost
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

@Composable
internal fun SiteTextSettings(model: BrowserModel) {
    val prefs = model.settings
    val tab = model.activeTab
    val host = appearanceHost(tab?.url.orEmpty())
    val temporary = tab?.isPrivate == true
    val saved = remember(prefs.siteTextSizes) { JSONObject(prefs.siteTextSizes) }
    Section("Website size") {
        Range(uiText("Default for websites"),prefs.defaultZoom.toDouble(),50.0,300.0,5.0,"%") { model.setDefaultZoom(it.toInt()) }
        Note(uiText("WebView tabs resize text. Gribble zooms the entire page. Both use the same size setting."))
        if (temporary) Note(uiText("This site’s size lasts until the last no-history tab closes. The default applies to all tabs."))
        if (host != null) {
            Range(host,model.pageTextSize.toDouble(),50.0,300.0,5.0,"%") { model.setSiteSize(host,temporary,it.toInt()) }
            if (if (temporary) host in prefs.privateTextSizes else saved.has(host)) {
                TextButton(onClick=model::resetZoom) {
                    Text(if (temporary) uiText("Use regular site size") else uiText("Use default size"))
                }
            }
        }
        val sizes = if (temporary) prefs.privateTextSizes else remember(saved) {
            saved.keys().asSequence().associateWith { saved.getInt(it) }
        }
        HostOverrides(uiText("Website size"),temporary,sizes,{ model.setSiteSize(it,temporary,null) },{
            if (temporary) prefs.privateTextSizes = emptyMap() else prefs.siteTextSizes = "{}"
            model.engine.refreshTextSizes()
        }) { name, size ->
            DarkNumber(name,size.toDouble(),50.0,300.0,"%",prefs.defaultZoom.toDouble(),true) {
                model.setSiteSize(name,temporary,it.toInt())
            }
        }
    }
}
