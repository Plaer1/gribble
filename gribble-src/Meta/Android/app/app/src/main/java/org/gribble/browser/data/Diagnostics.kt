package org.gribble.browser.data

import org.gribble.browser.uiText
import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import org.json.JSONObject

internal const val CACHE_LIMIT = "network.http_cache.maximum_size_mb"
internal const val MAX_CACHE_MIB = Long.MAX_VALUE / (1024 * 1024)

internal fun cacheLimitMiB(input: String, gib: Boolean): Long? {
    val factor = if (gib) 1024L else 1L
    val size = input.toLongOrNull() ?: return null
    return if (size in 1..MAX_CACHE_MIB / factor) size * factor else null
}

internal fun UserSettings.cacheConfig() = JSONObject()
    .put(CACHE_LIMIT,requireNotNull(cacheLimitMiB(diskCacheMiB,false)))

private const val FEEDBACK = "ui.toolbar.show_feedback_button"
private const val DEBUG = "debug.ui.show_advanced_debug_menu"
private const val MONITOR = "debug.ui.show_tab_performance_monitor"

internal fun UserSettings.diagnosticOptions() = cacheConfig()
    .put(FEEDBACK,showFeedback).put(DEBUG,debugMenu).put(MONITOR,tabMonitor)

internal fun prepareDiagnostics(draft: JSONObject): UserSettings.() -> Unit {
    val options = draft.getJSONObject("configVariables")
    val limit = options.get(CACHE_LIMIT)
    require(limit is Long || limit is Int)
    val cache = requireNotNull(cacheLimitMiB(limit.toString(),false))
    val feedback = options.get(FEEDBACK) as Boolean
    val debug = options.get(DEBUG) as Boolean
    val monitor = options.get(MONITOR) as Boolean
    val review = when (draft.getString("crashReportSending")) {
        "ask" -> true
        "never" -> false
        else -> error(uiText("Invalid crash report option"))
    }
    return {
        diskCacheMiB = cache.toString()
        showFeedback = feedback
        debugMenu = debug
        tabMonitor = monitor
        setCrashReview(review)
    }
}

internal fun UserSettings.setCrashReview(enabled: Boolean, now: Long = System.currentTimeMillis()) {
    if (enabled != (reviewSince > 0)) crashReviewStart = if (enabled) now.toString() else ""
}

internal data class ExitSummary(val time: Long, val kind: String)

internal fun exitSummary(time: Long, reason: Int, since: Long): ExitSummary? {
    if (since <= 0 || time < since) return null
    return ExitSummary(time, when (reason) {
        ApplicationExitInfo.REASON_CRASH -> uiText("App crash")
        ApplicationExitInfo.REASON_CRASH_NATIVE -> uiText("Native crash")
        ApplicationExitInfo.REASON_ANR -> uiText("App stopped responding")
        else -> return null
    })
}

// Android owns retention. Read no trace, command line, description or process state.
internal fun recentExits(context: Context, since: Long): List<ExitSummary> {
    if (since <= 0) return emptyList()
    return context.getSystemService(ActivityManager::class.java)
        .getHistoricalProcessExitReasons(context.packageName,0,64)
        .filter { it.processName == context.packageName }
        .mapNotNull { exitSummary(it.timestamp,it.reason,since) }
        .sortedByDescending { it.time }.take(10)
}
