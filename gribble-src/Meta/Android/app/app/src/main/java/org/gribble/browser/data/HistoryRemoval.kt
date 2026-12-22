package org.gribble.browser.data

import android.net.InetAddresses
import android.net.Uri
import java.net.IDN

/** Match LibWebView HistoryStore's site boundary using the bundled suffix list. */
internal fun historySite(url: String, suffixes: Set<String>): String? {
    val host = Uri.parse(url).host?.trimEnd('.')?.lowercase()?.takeIf { it.isNotEmpty() } ?: return null
    if (InetAddresses.isNumericAddress(host.removeSurrounding("[","]"))) return host
    val ascii = runCatching { IDN.toASCII(host,IDN.USE_STD3_ASCII_RULES).lowercase() }.getOrNull() ?: return host
    val labels = ascii.split('.')
    for (i in labels.indices) {
        val suffix = labels.drop(i).joinToString(".")
        if ("!$suffix" in suffixes) return suffix
        val wildcard = i < labels.lastIndex && "*."+suffix.substringAfter('.') in suffixes
        if (suffix in suffixes || wildcard || i == labels.lastIndex)
            return labels.drop((i-1).coerceAtLeast(0)).joinToString(".")
    }
    return host
}

internal class HistoryRemoval(private val suffixes: Set<String>) {
    private val pages = mutableSetOf<String>()
    private val sites = mutableSetOf<String>()

    fun add(url: String, wholeSite: Boolean) {
        val site = if (wholeSite) historySite(url,suffixes) else null
        if (site == null) pages.add(url) else sites.add(site)
    }

    fun matches(url: String) = url in pages || (sites.isNotEmpty() && historySite(url,suffixes) in sites)
}
