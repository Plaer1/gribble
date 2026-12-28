package org.gribble.browser

fun main() {
    val suffix = "example.org:8443/a%2Fb?q=http%3A%2F%2Ftest.org&x=+%23#%2B"
    check(incomingWebLink("http://$suffix") == "https://$suffix")
    check(incomingWebLink("https://$suffix") == "https://$suffix")
    check(incomingWebLink("HTTP://[::1]/") == "https://[::1]/")
    check(incomingWebLink("http://example.org:80/%2F?x=:80#part") == "https://example.org/%2F?x=:80#part")
    check(incomingWebLink("HTTP://[::1]:080") == "https://[::1]")
    check(incomingWebLink("https://example.org:80/") == "https://example.org:80/")
    check(incomingWebLink("https://example.org/हिन्दी?字=一") == "https://example.org/हिन्दी?字=一")
    for (bad in listOf(null, "", "example.org", "javascript:alert(1)", "content://docs/a",
        "file:///a", "intent://example.org", "//example.org", "http:example.org", "https:///a",
        "https://trusted.example@other.example", "http://example.org:65536", "http://example.org:0",
        "https://example.org/path%zz", "https://example.org\\@other.example", "http://example.org/\n")) {
        check(incomingWebLink(bad) == null) { "Accepted invalid input: $bad" }
    }
}
