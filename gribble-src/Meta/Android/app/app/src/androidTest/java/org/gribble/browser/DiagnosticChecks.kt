package org.gribble.browser

import android.app.ApplicationExitInfo
import android.content.Context
import org.gribble.browser.data.*
import org.gribble.browser.ui.shared.timingLabel

internal fun diagnosticChecks(context: Context) {
    val prefs = UserSettings(context)
    val original = prefs.desktopDraft()
    for (name in listOf("127.0.0.1","::1","ns.example.org","ns.example.org."))
        check(validDnsServer(name)) { name }
    for (bad in listOf("","https://example.org","a..org","-a.test","host:443","999.1.1.1","user@host","host/name"))
        check(!validDnsServer(bad)) { bad }
    val resolver = customDns("ns.example.org",853,"tls",true)
    check(checkedDns(resolver).getBoolean("dnssec"))
    for ((key,value) in listOf("port" to 0,"port" to 65536,"port" to "53","server" to "","type" to "http","dnssec" to 1,"forciblyEnabled" to true))
        check(runCatching { checkedDns(org.json.JSONObject(resolver.toString()).put(key,value)) }.isFailure)
    val since = prefs.crashReviewStart
    try {
        prefs.setCrashReview(false)
        check(prefs.reviewSince == 0L && recentExits(context,0).isEmpty())
        val draft = prefs.desktopDraft().put("crashReportSending","ask")
        val config = draft.getJSONObject("configVariables")
        config.put("debug.ui.show_advanced_debug_menu",true)
            .put("debug.ui.show_tab_performance_monitor",true)
            .put("ui.toolbar.show_feedback_button",true)
        check(cacheLimitMiB("5",true) == 5120L)
        check(cacheLimitMiB("0",false) == null && cacheLimitMiB("8589934592",true) == null)
        check(cacheLimitMiB(MAX_CACHE_MIB.toString(),false) == MAX_CACHE_MIB)
        for (invalid in listOf(0,-1,1.5,"10",MAX_CACHE_MIB+1)) {
            config.put(CACHE_LIMIT,invalid)
            check(runCatching { prepareDiagnostics(draft) }.isFailure)
        }
        config.put(CACHE_LIMIT,237)
        prepareDiagnostics(draft)(prefs)
        check(UserSettings(context).nativeWebsiteSettings().getJSONObject("configVariables").getLong(CACHE_LIMIT) == 237L)
        check(prefs.desktopDraft().getJSONObject("configVariables").getLong(CACHE_LIMIT) == 237L)
        check(prefs.debugMenu && prefs.tabMonitor && prefs.showFeedback && prefs.reviewSince > 0)
        val start = prefs.reviewSince
        prefs.setCrashReview(true, start+1)
        check(prefs.reviewSince == start && UserSettings(context).reviewSince == start)
        check(exitSummary(start,ApplicationExitInfo.REASON_CRASH_NATIVE,start)?.kind == "Native crash")
        check(exitSummary(start-1,ApplicationExitInfo.REASON_CRASH,start) == null)
        check(exitSummary(start,ApplicationExitInfo.REASON_ANR,0) == null)
        check(exitSummary(start,ApplicationExitInfo.REASON_USER_REQUESTED,start) == null)
        check(timingLabel("[194,24]") == "Load 194 ms  ·  24 recorded resources")
        for (invalid in listOf("null","[0,3]","[-2,2]","[12,5,8]","[1,-1]")) check(timingLabel(invalid) == null)
        draft.put("crashReportSending","always")
        check(runCatching { prepareDiagnostics(draft) }.isFailure)
        draft.put("crashReportSending","never")
        config.put("debug.ui.show_tab_performance_monitor","true")
        check(runCatching { prepareDiagnostics(draft) }.isFailure && prefs.reviewSince == start)
    } finally {
        prepareDiagnostics(original)(prefs)
        prefs.crashReviewStart = since
    }
}
