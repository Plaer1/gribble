package org.gribble.browser.data

import org.gribble.browser.uiText
import org.json.JSONArray
import org.json.JSONObject

internal const val MAX_STARTUP_PAGES = 32
private const val DASHBOARD = "about:newtab"

internal fun startupAddress(raw: String): String? = when (val value = raw.trim()) {
    DASHBOARD, "about:blank" -> value
    else -> dashboardAddress(value)?.takeIf { it.toByteArray().size <= 4096 }
}

private fun String.destination() = startupAddress(this) ?: DASHBOARD

internal fun UserSettings.desktopStartup(): JSONObject {
    val pages = launchPages.lineSequence().mapNotNull(::startupAddress).take(MAX_STARTUP_PAGES).toList()
    val mode = when (startup) {
        "restore" -> "last-session"
        "home" -> "homepage"
        "pages" -> if (pages.isNotEmpty()) "specific-pages" else "start-page"
        else -> "start-page"
    }
    return JSONObject().put("mode",mode)
        .put("startPageURL",if (startup == "dashboard" || startup == "pages" && pages.isEmpty()) DASHBOARD else startPage.destination())
        .put("homepageURL",homepage.destination())
        .put("startupURLs",JSONArray(pages))
        .put("lazyRestoreTabs",lazyRestore)
        .put("newTabPageMode",newTabMode)
        .put("specificNewTabPageURL",newTabAddress.destination())
}

private fun String.validatedDestination(): String {
    require(startsWith("https://",true) || startsWith("http://",true) || this == DASHBOARD || this == "about:blank")
    return requireNotNull(startupAddress(this))
}

// Desktop URL serialization adds a slash to a bare origin. Preserve the user's
// original spelling and unfinished Android fields on unrelated changes.
private fun String.canonicalAddress(): String {
    if (!startsWith("https://")) return this
    val end = indexOfAny(charArrayOf('/','?','#'),8).let { if (it < 0) length else it }
    val origin = substring(0,end).lowercase().removeSuffix(":443")
    val path = substring(end)
    return origin + (if (path.startsWith('/')) path else "/$path")
}

private fun JSONObject.pages(): List<String> {
    val urls = getJSONArray("startupURLs")
    require(urls.length() <= MAX_STARTUP_PAGES)
    return List(urls.length()) { urls.getString(it).validatedDestination() }
}

internal fun prepareStartupChanges(data: JSONObject): UserSettings.() -> Unit {
    val home = data.getString("homepageURL").validatedDestination()
    val start = data.getString("startPageURL").validatedDestination()
    val specific = data.getString("specificNewTabPageURL").validatedDestination()
    val pages = data.pages()
    val lazy = data.getBoolean("lazyRestoreTabs")
    val mode = when (data.getString("mode")) {
        "last-session" -> "restore"
        "homepage" -> "home"
        "start-page" -> if (start == DASHBOARD) "dashboard" else "start"
        "specific-pages" -> "pages".also { require(pages.isNotEmpty()) }
        else -> error(uiText("Unknown launch mode"))
    }
    val newMode = data.getString("newTabPageMode")
    require(newMode in setOf("dashboard","blank","homepage","specific"))
    return {
        val before = desktopStartup()
        fun changed(key: String, value: String) = before.getString(key).canonicalAddress() != value.canonicalAddress()
        if (changed("homepageURL",home)) homepage = home
        if (changed("startPageURL",start)) startPage = start
        if (changed("specificNewTabPageURL",specific)) newTabAddress = specific
        if (before.pages().map { it.canonicalAddress() } != pages.map { it.canonicalAddress() })
            launchPages = pages.joinToString("\n")
        if (startup == "restore" && mode != "restore") savedSession = ""
        if (before.getString("mode") != data.getString("mode") || changed("startPageURL",start))
            startup = mode
        newTabMode = newMode
        lazyRestore = lazy
    }
}
