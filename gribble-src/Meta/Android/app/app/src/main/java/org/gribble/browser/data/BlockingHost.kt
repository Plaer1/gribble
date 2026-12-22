package org.gribble.browser.data

import android.icu.text.IDNA
import java.net.URI

private val siteNames = IDNA.getUTS46Instance(IDNA.NONTRANSITIONAL_TO_ASCII or IDNA.CHECK_BIDI or IDNA.CHECK_CONTEXTJ)

// Match LibWeb's exact site key. An exception never exempts a different subdomain.
internal fun blockingHost(raw: String): String? {
    val host = raw.trim().lowercase().removeSuffix(".")
    if (host.isEmpty() || host.any { it.isWhitespace() || it in "/\\?#@*%" }) return null
    if (host.startsWith('[') && host.endsWith(']')) {
        return runCatching { URI("https://$host/").host }.getOrNull()?.takeIf { it == host }
    }
    if (host.any { it in "[]:" }) return null
    val info = IDNA.Info()
    val ascii = siteNames.nameToASCII(host,StringBuilder(),info).toString()
    return ascii.takeUnless { info.hasErrors() || it.isEmpty() || it.endsWith('.') }
}

internal fun blockingSite(url: String) = appearanceHost(url)?.let(::blockingHost)

internal fun UserSettings.exemptSites() = blockerExceptions.lineSequence().mapNotNull(::blockingHost).toSet()
