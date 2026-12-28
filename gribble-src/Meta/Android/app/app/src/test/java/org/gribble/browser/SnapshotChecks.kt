package org.gribble.browser

import org.gribble.browser.ui.pages.SnapshotMatches

fun main() {
    val html = "a".repeat(2047) + "😎" + "Hello" + "a".repeat(62000) + "HELLO"
    val pages = SnapshotMatches(html, "")
    check((0 until pages.count).joinToString("") {
        val page = pages.page(it)
        check(!page.text.last().isHighSurrogate() && page.match == null)
        page.text
    } == html)
    val find = SnapshotMatches(html, "hello")
    check(find.count == 2)
    for (index in 0 until find.count) {
        val page = find.page(index)
        check(page.text.substring(checkNotNull(page.match)).startsWith("hello", ignoreCase = true))
    }
    check(SnapshotMatches(html, "missing").count == 0)
    check(SnapshotMatches("", "").page(0).text == "")
}
