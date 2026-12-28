package org.gribble.browser.engine

internal fun downloadName(raw: String): String {
    val leaf = raw.substringAfterLast('/').substringAfterLast('\\')
        .replace(Regex("""[\p{Cc}\p{Cf}<>:"|?*]"""), "_").trim { it == '.' || it.isWhitespace() }
    // Leave room for the provider's collision suffix even for multibyte names.
    var name = leaf.take(150)
    while (name.toByteArray().size > 225) name = name.dropLast(1)
    return name.trimEnd { it.isHighSurrogate() || it == '.' || it.isWhitespace() }.ifBlank { "download" }
}
