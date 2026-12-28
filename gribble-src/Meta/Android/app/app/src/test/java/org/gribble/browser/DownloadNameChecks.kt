package org.gribble.browser

import org.gribble.browser.engine.downloadName

fun main() {
    check(downloadName("../../subdir/../test.png") == "test.png")
    check(downloadName("path\\folder\\a.bin") == "a.bin")
    check(downloadName("..") == "download")
    check(downloadName("..  ") == "download")
    check(downloadName("a\u202eb\u0000\n.jpg") == "a_b__.jpg")
    check(downloadName("报告.png") == "报告.png")
    val emoji = downloadName("🐧".repeat(130))
    check(emoji.toByteArray().size <= 225 && !emoji.last().isHighSurrogate())
}
