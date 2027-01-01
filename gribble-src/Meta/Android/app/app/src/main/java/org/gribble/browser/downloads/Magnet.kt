package org.gribble.browser.downloads

import java.net.URI
import java.net.URLDecoder

/** Local display data only. The engine verifies the original identifiers after consent. */
internal data class Magnet(val hashes: List<String>, val name: String?, val hosts: List<String>)

private val hashPattern = Regex("urn:(?:btih:(?:[a-f0-9]{40}|[a-z2-7]{32})|btmh:1220[a-f0-9]{64})", RegexOption.IGNORE_CASE)
private fun clean(value: String) = value.filterNot { it.isISOControl() || it.category == CharCategory.FORMAT }.take(200)

internal fun parseMagnet(input: String): Magnet? {
    if (input.length > 16384 || !input.startsWith("magnet:?",true) || input.any(Char::isISOControl)) return null
    val ids = linkedMapOf<String,String>()
    val hosts = linkedSetOf<String>()
    var displayName: String? = null
    return try {
        for (parameter in input.substringAfter('?').substringBefore('#').split('&')) {
            val key = parameter.substringBefore('=')
            val value = URLDecoder.decode(parameter.substringAfter('=',""),"UTF-8")
            when (key) {
                "xt" -> {
                    if (!hashPattern.matches(value)) return null
                    val kind = value.substringBeforeLast(':').lowercase()
                    if (kind in ids && !ids[kind].equals(value,ignoreCase=true)) return null
                    ids[kind] = value
                }
                "dn" -> displayName = clean(value)
                "tr" -> {
                    val tracker = URI(value)
                    if (tracker.scheme?.lowercase() !in setOf("http","https","udp") || tracker.host.isNullOrBlank()) return null
                    hosts.add(tracker.host)
                }
            }
        }
        if (ids.isEmpty()) null else Magnet(ids.values.toList(),displayName,hosts.toList())
    } catch (_: IllegalArgumentException) {
        null
    } catch (_: java.net.URISyntaxException) {
        null
    }
}
