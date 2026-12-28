package org.gribble.browser.data

import java.net.URLDecoder

// Match desktop CopyWithoutTracking. Decode keys only. Preserve query bytes and fragments.
private val signedKeys = setOf("sig","signature","oauth_signature","hmac","access_token","token","key-pair-id")
private val trackers = setOf("fbclid","gclid","dclid","msclkid","gbraid","wbraid","ttclid",
    "mc_cid","mc_eid","igshid","srsltid")

internal fun withoutTracking(url: String): String {
    if (!url.startsWith("https://",true) && !url.startsWith("http://",true)) return url
    val base = url.substringBefore('#')
    if ('?' !in base) return url
    val fields = base.substringAfter('?').split('&')
    val kept = fields.filter { field ->
        val key = try {
            URLDecoder.decode(field.substringBefore('='), "UTF-8").lowercase()
        } catch (_: IllegalArgumentException) { return url }
        if (key in signedKeys || key.endsWith("-signature")) return url
        !key.startsWith("utm_") && key !in trackers
    }
    if (fields.size == kept.size) return url
    val query = if (kept.isEmpty()) "" else kept.joinToString("&", prefix="?")
    return base.substringBefore('?') + query + url.substring(base.length)
}
