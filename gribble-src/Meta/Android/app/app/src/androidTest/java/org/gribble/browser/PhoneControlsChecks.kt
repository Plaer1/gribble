package org.gribble.browser

import android.webkit.CookieManager
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun phoneDraftChecks(settings: UserSettings) {
    widgetDraftChecks(settings)
    val draft = PhoneControls()
    val seed = draft.seed(settings,false)
    check(!seed.has("userScriptsText") && !seed.has("autoScripts") && !seed.getBoolean("isolated"))
    check(seed.getJSONObject("languages").length() == translationTargets.size)
    check(seed.getBoolean("gribbleByDefault") == settings.gribbleByDefault)
    check(seed.getBoolean("restoreGribble") == settings.restoreGribble)
    check(!draft.stage("phone-control/gribbleByDefault/gribble"))
    check(!draft.stage("phone-control/restoreGribble/1"))
    check(seed.getBoolean("restoreGribbleHistory")==settings.restoreGribbleHistory)
    check(!draft.stage("phone-control/restoreGribbleHistory/1"))
    check(runCatching { PhoneControls.prepare("""{"restoreGribble":"false"}""") }.isFailure)
    check(SettingTarget(2,"Tabs and startup","Default browser engine · Gribble or WebView").matches(listOf("renderer","Gribble")))
    for (bad in listOf("phone-control/loadingWallpaper/1","phone-control/thirdParty/1","phone-control/remoteDebugging/true",
            "phone-control/translation/xx","phone-control/autoScripts/true","phone-control/storage/false/true"))
        check(!draft.stage(bad))
    check(draft.result() == "{}")
    for (bad in listOf("""{"storage":"false"}""","""{"cookies":false,"autoScripts":true}""",
            """{"translation":"xx"}"""))
        check(runCatching { PhoneControls.prepare(bad) }.isFailure)
    for (lang in translationTargets.keys) check(draft.stage("phone-control/translation/$lang"))
    check(JSONObject(draft.result()).getString("translation") == "ar")
    check(seed.getString("translation") == settings.translateTarget)
}

// The full suite has two private WebViews at this point.
internal fun phoneControlViewChecks(model: BrowserModel) {
    val prefs = model.settings
    val views = model.tabs.map { requireNotNull(model.engine.webViewForTab(it.id)) }
    val initial = PhoneControls().seed(prefs,model.engine.isolatedSessions)
    val target = if (model.translateLang == "ja") "es" else "ja"
    val draft = PhoneControls()
    for (key in listOf("cookies","thirdParty","javascript","storage","images","desktop","historyOff",
            "comic","github","youtube","pause","loadingWallpaper"))
        check(draft.stage("phone-control/$key/${!initial.getBoolean(key)}"))
    check(draft.stage("phone-control/translation/$target"))
    val applyChanges = PhoneControls.prepare(draft.result())
    check(initial.toString() == PhoneControls().seed(prefs,model.engine.isolatedSessions).toString())
    check(model.privateSession && views.none { it.settings.javaScriptEnabled })
    val originalUA = views.first().settings.userAgentString
    applyChanges(model)
    check(!model.privateSession && model.tabs.all { it.isPrivate })
    check(model.translateLang == target && prefs.translateTarget == target)
    check(!CookieManager.getInstance().acceptCookie())
    for (view in views) {
        check(view.settings.javaScriptEnabled && view.settings.domStorageEnabled)
        check(view.settings.userAgentString != originalUA)
        check(view.settings.loadsImagesAutomatically == !initial.getBoolean("images"))
        check(CookieManager.getInstance().acceptThirdPartyCookies(view))
    }
    val changed = PhoneControls().seed(prefs,model.engine.isolatedSessions)
    for (key in listOf("comic","github","youtube","pause","loadingWallpaper"))
        check(changed.getBoolean(key) != initial.getBoolean(key))
    initial.remove("isolated")
    initial.remove("languages")
    PhoneControls.prepare(initial.toString())(model)
    check(model.privateSession && CookieManager.getInstance().acceptCookie())
    check(views.none { it.settings.javaScriptEnabled || it.settings.domStorageEnabled })
    check(views.all { it.settings.userAgentString == originalUA })
}

internal fun futureTabControlChecks(model: BrowserModel) {
    val prefs = model.settings
    val before = PhoneControls().seed(prefs,model.engine.isolatedSessions)
    before.remove("isolated")
    before.remove("languages")
    val source = model.activeTabId
    PhoneControls.prepare("""{"historyOff":false,"javascript":false,"storage":false,"thirdParty":false,"images":false,"desktop":true}""")(model)
    model.newTab("")
    val created = model.activeTabId
    val view = requireNotNull(model.engine.webViewForTab(created))
    check(model.activeTab?.isPrivate == false && created != source)
    check(!view.settings.javaScriptEnabled && !view.settings.domStorageEnabled && !view.settings.loadsImagesAutomatically)
    check(!CookieManager.getInstance().acceptThirdPartyCookies(view))
    check(view.settings.userAgentString != android.webkit.WebSettings.getDefaultUserAgent(view.context))
    model.selectTab(source)
    model.closeTab(created)
    PhoneControls.prepare(before.toString())(model)
}
