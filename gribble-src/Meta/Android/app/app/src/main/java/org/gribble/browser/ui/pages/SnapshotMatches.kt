package org.gribble.browser.ui.pages

/** Page long HTML, including minified single lines, without splitting UTF-16 pairs. */
internal class SnapshotMatches(private val html: String, query: String) {
    data class Page(val text: String, val match: Int?)

    private val pageSize = 2048
    private val hits = buildList {
        if (query.isEmpty()) return@buildList
        var offset = html.indexOf(query, ignoreCase = true)
        while (offset >= 0) {
            add(offset)
            offset = html.indexOf(query, offset + query.length, ignoreCase = true)
        }
    }
    val count = if (query.isEmpty()) (html.length + pageSize - 1) / pageSize else hits.size

    private fun boundary(offset: Int): Int =
        if (offset > 0 && html.getOrNull(offset)?.isLowSurrogate() == true) offset - 1 else offset

    fun page(index: Int): Page {
        val hit = hits.getOrNull(index)
        val start = boundary(if (hit == null) index * pageSize else maxOf(0, hit - 96))
        val end = boundary(minOf(html.length, if (hit == null) (index + 1) * pageSize else start + pageSize))
        return Page(html.substring(start, end), hit?.minus(start))
    }
}
