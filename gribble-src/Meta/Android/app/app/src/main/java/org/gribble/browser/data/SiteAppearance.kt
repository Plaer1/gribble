package org.gribble.browser.data

import android.net.Uri
import org.json.JSONObject

internal fun appearanceHost(url: String): String? = Uri.parse(url).let {
    if (!it.scheme.equals("https",true) || it.userInfo != null) null
    else it.host?.lowercase()?.takeIf { host -> host.isNotBlank() && host.length<=255 }
}

internal fun UserSettings.darkChoice(host: String, privateTab: Boolean): Boolean? {
    if (privateTab) privateDarkChoices[host]?.let { return it }
    return JSONObject(darkOverrides).opt(host) as? Boolean
}

internal fun UserSettings.backgroundOnly(host: String, privateTab: Boolean): Boolean {
    if (privateTab && host in privateDarkChoices) return host in privateBackgroundOnly
    return darkChoice(host, false) == false && JSONObject(backgroundOnlyHosts).optBoolean(host)
}

internal fun UserSettings.setDarkChoice(host: String, privateTab: Boolean, enabled: Boolean?, backgroundOnly: Boolean = false) {
    require(!backgroundOnly || enabled == false)
    if (privateTab) {
        privateBackgroundOnly = if (backgroundOnly) privateBackgroundOnly + host else privateBackgroundOnly - host
        privateDarkChoices = if (enabled == null) privateDarkChoices - host else privateDarkChoices + (host to enabled)
    } else {
        backgroundOnlyHosts = JSONObject(backgroundOnlyHosts).apply {
            if (backgroundOnly) put(host,true) else remove(host)
        }.toString()
        darkOverrides = JSONObject(darkOverrides).apply {
            if (enabled == null) remove(host) else put(host,enabled)
        }.toString()
    }
}

internal fun UserSettings.textSize(host: String?, privateTab: Boolean): Int {
    val fallback = defaultZoom.toIntOrNull()?.coerceIn(50,300) ?: 100
    if (host == null) return fallback
    if (privateTab) privateTextSizes[host]?.let { return it }
    return JSONObject(siteTextSizes).optInt(host,fallback).coerceIn(50,300)
}

internal fun UserSettings.setTextSize(host: String, privateTab: Boolean, percent: Int?) {
    val size = percent?.coerceIn(50,300)
    if (privateTab) {
        privateTextSizes = if (size == null) privateTextSizes - host else privateTextSizes + (host to size)
    } else {
        siteTextSizes = JSONObject(siteTextSizes).apply {
            if (size == null) remove(host) else put(host,size)
        }.toString()
    }
}

internal fun UserSettings.forgetPrivateAppearance() {
    privateBackgroundOnly = emptySet()
    privateDarkChoices = emptyMap()
    privateTextSizes = emptyMap()
}
