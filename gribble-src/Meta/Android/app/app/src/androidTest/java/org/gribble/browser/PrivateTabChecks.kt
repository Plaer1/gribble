package org.gribble.browser

import android.app.Application
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun privateTabChecks(app: Application, model: BrowserModel, ui: (() -> Unit) -> Unit,
                             await: (String, () -> Boolean) -> Unit) {
    val home = app.cacheDir.resolve("native-tabs").listFiles()!!.single()
    val address = "https://example.org/?private-fixture"
    val host = "private-appearance.invalid"
    var regular = 0
    var privateId = 0
    var denied = false
    ui {
        regular = model.activeTabId
        model.settings.apply {
            gribbleByDefault=true
            startup="restore"
            restoreGribble=true
            filterLog=true
            confirmTabs=false
        }
        check(!model.canReopenClosedTab)
        model.newPrivateTab(address)
        privateId=model.activeTabId
        check(model.activeTab?.isPrivate==true && model.engine.nativeTab?.isPrivate==true)
        check(model.engine.webViewForTab(privateId)==null)
        model.settings.setDarkChoice(host,true,true)
        model.settings.setTextSize(host,true,145)
    }
    await("private renderer") { model.engine.nativeTab?.ready==true && model.activeTab?.title=="Example Domain" && !model.isLoading }
    ui {
        val tab = requireNotNull(model.engine.nativeTab)
        check(tab !in model.engine.regularNativeTabs)
        model.engine.updateViews()
        tab.refreshLog()
        check(!tab.log.busy && !tab.log.failed && tab.log.rows.isEmpty())
        check(tab.surface!!.requestLog(true,null) { ok,_,rows -> denied = !ok && rows.length()==0 })
        check(model.library.history.none { it.url.contains("private-fixture") })
        check(model.tabControls.preview(model.activeTab!!)==null)
        model.saveSession()
        check(!model.settings.savedSession.contains("private-fixture"))
        check(!model.settings.desktopDraft().toString().contains(host))
        val style=JSONObject(model.settings.liveWebsiteStyle(true)).getJSONObject("temporary")
        check(style.getJSONObject("forceDarkPerHost").getBoolean(host))
        check(style.getJSONObject("zoomPerHost").getDouble(host)==1.45)
        check(!model.settings.liveWebsiteStyle(false).contains(host))
        model.duplicateActiveTab()
        check(model.activeTab?.isPrivate==true && model.engine.nativeTab?.isPrivate==true)
        model.closeActiveTab()
        model.selectTab(privateId)
        check(model.settings.privateTextSizes[host]==145)
    }
    await("private Hub log refusal") { denied }
    for (root in home.parentFile!!.listFiles().orEmpty()) {
        val file=root.resolve("XDG_CONFIG_HOME/Ladybird/Settings.json")
        if (file.exists()) check(!file.readText().contains(host))
    }
    ui {
        model.closeTab(privateId)
        check(model.settings.privateDarkChoices.isEmpty() && model.settings.privateTextSizes.isEmpty())
        check(!model.canReopenClosedTab)
        model.selectTab(regular)
        check(model.engine.nativeTab?.ready==true)
        model.updatePrivateSession(true)
        model.openNativeTab()
        check(model.activeTab?.isPrivate==true && model.engine.nativeTab?.isPrivate==true)
        model.closeActiveTab()
        model.updatePrivateSession(false)
    }
    await("private cleanup") { home.parentFile!!.listFiles()?.singleOrNull()==home }
}
