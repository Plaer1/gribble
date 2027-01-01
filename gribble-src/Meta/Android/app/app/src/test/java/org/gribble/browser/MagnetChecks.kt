package org.gribble.browser

import org.gribble.browser.downloads.parseMagnet

fun main() {
    val v1 = "urn:btih:" + "01".repeat(20)
    val v2 = "urn:btmh:1220" + "02".repeat(32)
    check(parseMagnet("magnet:?xt=$v2")?.hashes == listOf(v2))
    check(parseMagnet("magnet:?xt=urn:btih:" + "A".repeat(32)) != null)
    val hybrid = checkNotNull(parseMagnet("magnet:?xt=$v1&xt=$v2&dn=File%0AName&tr=https%3A%2F%2Fuser%3Apass%40tracker.test%2Fsecret"))
    check(hybrid.name=="FileName" && hybrid.hashes==listOf(v1,v2))
    check(hybrid.hosts==listOf("tracker.test"))
    check(parseMagnet("magnet:?xt=$v1&xt=urn:btih:" + "ff".repeat(20)) == null)
    check(parseMagnet("magnet:?xt=$v2&tr=file:///bad") == null)
    check(parseMagnet("magnet:?xt=$v1&dn=%ZZ") == null)
    check(parseMagnet("magnet:?xt=$v2&dn="+"x".repeat(16384)) == null)
    check(parseMagnet("magnet:?xt="+v2.dropLast(1)) == null)
    check(parseMagnet("magnet:?xt=$v1\n") == null)
    check(parseMagnet("https://example.com/?xt=$v1") == null)
}
