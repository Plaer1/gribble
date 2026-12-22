package org.gribble.browser

import android.content.Context
import org.gribble.browser.data.*
import org.json.JSONArray

internal fun startupChecks(context: Context) {
    val prefs = UserSettings(context)
    prefs.startup = "restore"
    prefs.savedSession = "keep"
    prefs.homepage = "work in progress"
    prefs.newTabMode = "dashboard"
    prefs.newTabAddress = "Example.org"
    prefs.launchPages = "unfinished address"
    val start = prefs.desktopStartup()
    start.put("specificNewTabPageURL","https://example.org/")
    prepareStartupChanges(start)(prefs)
    check(prefs.savedSession == "keep" && prefs.homepage == "work in progress")
    check(prefs.newTabAddress == "Example.org" && prefs.launchPages == "unfinished address")

    start.put("mode","start-page").put("startPageURL","about:blank")
        .put("newTabPageMode","specific").put("specificNewTabPageURL","https://example.org/page")
    prepareStartupChanges(start)(prefs)
    check(prefs.savedSession.isEmpty() && prefs.startup == "start" && prefs.startPage == "about:blank")
    check(prefs.newTabTarget() == "https://example.org/page")
    start.put("mode","homepage").put("homepageURL","http://example.com/")
        .put("newTabPageMode","blank").put("lazyRestoreTabs",false)
    prepareStartupChanges(start)(prefs)
    check(prefs.startup == "home" && prefs.homepage == "https://example.com/" && !prefs.lazyRestore)
    check(prefs.newTabTarget() == "about:blank")

    val pages = JSONArray(List(32) { "https://example.org/$it" })
    start.put("mode","specific-pages").put("startupURLs",pages)
    prepareStartupChanges(start)(prefs)
    check(prefs.startup == "pages" && prefs.launchPages.lines().size == 32)
    pages.put("about:blank")
    check(runCatching { prepareStartupChanges(start) }.isFailure)
    start.put("startupURLs",JSONArray().put("about:newtab"))
    for (bad in listOf("file:///private", "javascript:void(0)", "https://name@example.org/", "about:settings")) {
        start.put("homepageURL",bad)
        check(runCatching { prepareStartupChanges(start) }.isFailure)
    }
    prefs.discardMinutes = "76"
    val tabs = prefs.desktopTabs()
    check(tabs.getBoolean("automaticHibernationEnabled"))
    check(tabs.getInt("automaticHibernationTimeoutMinutes") == 76)
    tabs.put("automaticHibernationTimeoutMinutes",10081)
    check(runCatching { prepareTabChanges(tabs) }.isFailure)
    tabs.put("automaticHibernationTimeoutMinutes",120)
    prepareTabChanges(tabs)(prefs)
    check(prefs.discardMinutes == "120")
    tabs.put("automaticHibernationEnabled",false)
    prepareTabChanges(tabs)(prefs)
    check(prefs.discardMinutes == "0")
}
