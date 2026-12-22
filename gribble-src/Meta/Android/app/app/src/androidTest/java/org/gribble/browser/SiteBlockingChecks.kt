package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.*
import org.gribble.browser.engine.GribbleFilter
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.siteBlockingChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val host = "news.example.org"
    val tracker = org.gribble.browser.engine.PageRequests()
    val first = checkNotNull(tracker.started("https://$host/"))
    tracker.intercept("https://$host/")
    check(tracker.current === first)
    tracker.finished()
    tracker.intercept("https://$host/")
    val second = tracker.current
    check(second !== first && tracker.started("https://$host/") === second)
    first.blocks.value = 1
    check(second.blocks.value == 0)
    check(blockingHost("News.Example.ORG.") == host)
    check(blockingHost("münchen.example") == "xn--mnchen-3ya.example")
    for (bad in listOf("*.example.org","example.org:443","https://example.org/","a b","user@site")) check(blockingHost(bad)==null)
    UserSettings(app).apply {
        startup="dashboard"
        blockContent=true
        privateSession=false
        blockerExceptions="example.org"
        useMyFilters=true
        filterRules="||ads.example.invalid^"
        dynamicRules=""
        images=true
        filterLog=true
    }
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    fun await(label: String, test: () -> Boolean) {
        repeat(120) {
            var ok = false
            ui { ok = test() }
            if (ok) return
            SystemClock.sleep(120)
        }
        ui { error("$label ${GribbleFilter.snapshot().take(3)} ${GribbleFilter.count.get()} ${model.activeTab} ${model.engine.pageBlocks(model.activeTabId)?.value}") }
    }
    fun load(resource: Boolean) {
        val html = if (resource) "<img src='https://ads.example.invalid/blocked.png'>" else "<p>Next</p>"
        model.engine.loadHtml("<title>Test</title>$html",model.activeTabId,"https://$host/")
    }
    try {
        ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
        await("startup") { model.tabs.isNotEmpty() }
        check(GribbleFilter.blocked(android.net.Uri.parse("https://ads.example.invalid/blocked.png"),"https://$host/","image","GET",true)) {
            "Filter rejected test case ${GribbleFilter.failure.value}"
        }
        ui {
            check(GribbleFilter.exempt("EXAMPLE.org.") && !GribbleFilter.exempt(host))
            model.newTab("about:blank",gribble=false)
            load(true)
        }
        await("blocked") { model.engine.pageBlocks(model.activeTabId)?.value==1 && GribbleFilter.snapshot().any { it.site==host && it.decision=="Blocked" } }
        findVisible("Site blocking controls",true)
        findVisible("1 blocked on this page")
        Thread.sleep(400)
        val shot = checkNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("site-block-panel.png").outputStream().use {
                shot.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { shot.recycle() }
        findVisible("Block content on this site",true)
        await("exempt") { GribbleFilter.exempt(host) && host in UserSettings(app).exemptSites() }
        ui { load(true) }
        await("early exception") {
            model.engine.pageBlocks(model.activeTabId)?.value==0 &&
                GribbleFilter.snapshot().any { it.site==host && it.destination=="ads.example.invalid" && it.decision=="Exempt" }
        }
        findVisible("Block content on this site",true)
        await("restored") { !GribbleFilter.exempt(host) && model.settings.blockerExceptions=="example.org" }
        findVisible("Done",true)
        ui { load(false) }
        await("cleared") { model.engine.pageBlocks(model.activeTabId)?.value==0 }
        ui { GribbleFilter.clear() }
        ui { model.updateContentBlocking(false) }
        findVisible("Site blocking controls",true)
        findVisible("Content blocking is off for all sites.")
        findVisible("Done",true)
        ui {
            model.updateContentBlocking(true)
            model.newTab("about:blank",isPrivate=true,gribble=false)
            load(true)
        }
        await("private") { model.engine.pageBlocks(model.activeTabId)?.value==1 }
        findVisible("Site blocking controls",true)
        findVisible("Open a regular tab to save a site exception.")
        ui {
            model.setSiteBlocking(model.activeTabId,host,false)
            check(model.settings.blockerExceptions=="example.org")
            check(GribbleFilter.snapshot().none { it.destination=="ads.example.invalid" })
        }
        findVisible("Filter settings",true)
        findVisible("Block ads and trackers")
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
