package org.gribble.browser

import android.content.Context
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.desktopDraft
import org.gribble.browser.data.desktopPermissions
import org.gribble.browser.data.prepareDesktopChanges
import org.gribble.browser.data.desktopTabs
import org.gribble.browser.data.prepareTabChanges
import org.json.JSONObject
import org.gribble.browser.data.desktopFonts
import org.gribble.browser.data.resolvedInterfaceFont
import org.gribble.browser.data.installedInterfaceFont
import org.gribble.browser.data.fontChoices

internal fun desktopAppearanceChecks(context: Context) {
    val targets = SettingTarget.parse("""[["Settings","Appearance"],["Dark Reader","Text stroke"],["Background","Text size"]]""")
    check(targets.filter { it.matches(listOf("stroke","DARK")) }.single().index == 1)
    check(targets.filter { it.matches(listOf("text")) }.map { it.index } == listOf(1,2))
    check(targets.none { it.matches(listOf("missing")) })
    for (invalid in listOf("[]","[[1]]","[[]]","x".repeat(32001)))
        check(runCatching { SettingTarget.parse(invalid) }.isFailure)
    check(desktopSite("https://Example.org:8443/path?token=hidden#secret",false) == "https://example.org:8443")
    check(desktopSite("https://example.org",true) == null)
    check(desktopSite("https://user:pass@example.org/",false) == null)
    check(desktopSite("http://example.org/",false) == null)
    check(desktopSite("about:blank",false) == null)
    check(desktopSite("file:///secret.html",false) == null)
    check(desktopSite("https://example.org:8443/page",true) == null)
    nativePageChecks(context)
    startupChecks(context)
    desktopSearchChecks(context)
    desktopPermissionChecks(UserSettings(context))
    diagnosticChecks(context)
    desktopToolbarChecks(context)
    val prefs = UserSettings(context)
    phoneDraftChecks(prefs)
    val presentation = prefs.stackPresentation
    try {
        for (mode in listOf("accordion","compact","two-level")) {
            val change = prepareTabChanges(prefs.desktopTabs().put("tabStackPresentation",mode))
            change(prefs)
            check(UserSettings(context).desktopTabs().getString("tabStackPresentation") == mode)
        }
        check(runCatching { prepareTabChanges(prefs.desktopTabs().put("tabStackPresentation","unknown")) }.isFailure)
    } finally { prefs.stackPresentation = presentation }
    prefs.darkEnabled = false
    prefs.darkOverrides = """{"example.org":true}"""
    prefs.privateDarkChoices = mapOf("private.invalid" to false)
    prefs.background = """{"pattern":"rain","enabled":true,"size":1.8,"intensity":0.38,"controls":{},"lowMotion":true,"local":9}"""
    val siteDraft = prefs.desktopDraft()
    val siteContent = siteDraft.getJSONObject("content")
    siteContent.getJSONObject("forceDarkOptions").put("enableForPDF",false)
    siteContent.getJSONObject("forceDarkPerHost").put("unrelated.invalid",false).put("example.org",false)
    siteContent.getJSONObject("zoomPerHost").put("example.org",1.45)
    val applySite = prefs.prepareDesktopChanges(siteDraft,prefs.desktopPermissions(),setOf("rain"),prefs.background)
    check(JSONObject(prefs.darkOverrides).getBoolean("example.org"))
    applySite(prefs)
    check(!JSONObject(UserSettings(context).darkOptions).getBoolean("enableForPDF"))
    check(!prefs.desktopDraft().getJSONObject("content").getJSONObject("forceDarkOptions").getBoolean("enableForPDF"))
    siteContent.getJSONObject("forceDarkOptions").put("enableForPDF",true)
    check(!JSONObject(prefs.darkOverrides).getBoolean("example.org"))
    check(JSONObject(prefs.siteTextSizes).getInt("example.org") == 145)
    siteContent.getJSONObject("forceDarkPerHost").remove("example.org")
    siteContent.getJSONObject("zoomPerHost").remove("example.org")
    prefs.prepareDesktopChanges(siteDraft,prefs.desktopPermissions(),setOf("rain"),prefs.background)(prefs)
    check(JSONObject(prefs.darkOptions).getBoolean("enableForPDF"))
    check(!JSONObject(prefs.darkOverrides).has("example.org"))
    check(!JSONObject(prefs.darkOverrides).getBoolean("unrelated.invalid"))
    check(!JSONObject(prefs.siteTextSizes).has("example.org"))
    check(prefs.privateDarkChoices["private.invalid"] == false)
    prefs.darkOverrides = """{"example.org":true}"""
    val phone = prefs.phoneTabs
    val wide = prefs.wideTabs
    for (layout in listOf("left","right","top","bottom","unified")) {
        prefs.wideTabs = layout
        val tabs = prefs.desktopTabs()
        check(tabs.getString("tabBarPosition") == if (layout == "unified") "left" else layout)
        check(tabs.getBoolean("everythingInSidebar") == (layout == "unified"))
        prefs.wideTabs = "bottom"
        tabs.put("dimHibernatedTabs",false).put("tabOverflowMode","fixed-width-scroll").put("activeTabMinimumWidth",220)
        tabs.put("showUnreadIndicators",false).put("detectPageTitleNotifications",false).put("unreadIndicatorStyle","corner")
        prepareTabChanges(tabs)(prefs)
        check(!prefs.showUnread && !prefs.detectTabTitles && prefs.unreadStyle == "corner")
        check(prefs.desktopTabs().getString("unreadIndicatorStyle") == "corner")
        check(prefs.phoneTabs == phone && prefs.wideTabs == layout)
        check(!prefs.dimSleepingTabs && prefs.tabOverflow == "fixed-width-scroll" && prefs.activeMinimum == "220")
        for ((key,bad) in mapOf("tabBarPosition" to "sheet","unreadIndicatorStyle" to "unknown","tabOverflowMode" to "unknown","activeTabMinimumWidth" to 481)) {
            check(runCatching { prepareTabChanges(JSONObject(tabs.toString()).put(key,bad)) }.isFailure)
        }
    }
    prefs.wideTabs = wide
    prefs.closeButtons = "never"
    prefs.cyclePreview = true
    val patterns = setOf("rain","clanker-blueprint")
    check(resolvedInterfaceFont("theme","open-clank") == "comic")
    check(resolvedInterfaceFont("theme","neutral") == "system")
    check(resolvedInterfaceFont("system","open-clank") == "system")
    check(!installedInterfaceFont("gribble-unavailable-000"))
    val choices = fontChoices("open-clank")
    check(choices.keys == desktopFonts.keys + "theme")
    check(choices["theme"] == "Theme default (Comic Clank)")
    android.util.Log.i("GribbleCheck","Phone font choices ${choices.keys}")
    for (face in choices.keys) {
        prefs.interfaceFont = face
        prefs.interfaceSize = "19"
        val draft = prefs.desktopDraft()
        check(!draft.getJSONObject("backgroundNetworking").getBoolean("enabled"))
        check(!draft.toString().contains("private.invalid"))
        draft.getJSONObject("appearance").put("websiteColorScheme", "invalid")
        check(runCatching { prefs.prepareDesktopChanges(draft, prefs.desktopPermissions(), patterns, prefs.background) }.isFailure)
        draft.getJSONObject("appearance").put("websiteColorScheme", "dark")
        val next = draft.getJSONObject("appearance").getJSONObject("newTabBackground")
        next.remove("controls")
        next.put("pattern","clanker-blueprint")
        draft.getJSONObject("content").put("enableForceDark",true)
        val tabs = draft.getJSONObject("tabs")
        check(!tabs.getBoolean("showTabCloseButton"))
        check(tabs.getString("cyclerPresentation") == "thumbnails")
        tabs.put("maximumTabWidth",1201)
        check(runCatching { prefs.prepareDesktopChanges(draft, prefs.desktopPermissions(), patterns,prefs.background) }.isFailure)
        tabs.put("maximumTabWidth",300).put("compactTabStyle",true)
        tabs.put("leafDoubleClickAction","unknown")
        check(runCatching { prefs.prepareDesktopChanges(draft, prefs.desktopPermissions(), patterns,prefs.background) }.isFailure)
        tabs.put("leafDoubleClickAction","close")
        val apply = prefs.prepareDesktopChanges(draft, prefs.desktopPermissions(), patterns, prefs.background)
        check(!prefs.darkEnabled)
        next.put("pattern","unknown")
        check(runCatching { prefs.prepareDesktopChanges(draft, prefs.desktopPermissions(), patterns,prefs.background) }.isFailure)
        check(!prefs.darkEnabled)
        prefs.interfaceFont = "changed"
        prefs.interfaceSize = ""
        apply(prefs)
        check(prefs.phoneTabs == phone && prefs.wideTabs == wide)
        check(prefs.closeButtons == "never" && prefs.cyclePreview && prefs.compactTabs)
        check(prefs.maximumTabWidth == "300" && prefs.doubleTapTab == "close")
        val scene = JSONObject(prefs.background)
        check(scene.getString("pattern") == "clanker-blueprint")
        check(scene.getJSONObject("controls").length() == 0 && scene.getBoolean("lowMotion"))
        check(scene.getInt("local") == 9)
        check(prefs.websiteScheme == "dark")
        check(prefs.interfaceFont == face && prefs.interfaceSize == "19")
        check(prefs.darkEnabled && JSONObject(prefs.darkOverrides).getBoolean("example.org"))
        check(prefs.privateDarkChoices["private.invalid"] == false)
        prefs.darkEnabled = false
    }
}
