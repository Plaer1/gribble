package org.gribble.browser.data

import org.gribble.browser.engine.httpsOrigin
import java.net.URI

internal const val VISIT_WINDOW_MS = 30L * 24 * 60 * 60 * 1000
internal const val MAX_EARLIER_VISITS = 511

private fun visitAddress(address: String): String? {
    val origin = httpsOrigin(address) ?: return null
    val uri = URI(address)
    return origin + uri.rawPath.orEmpty().ifEmpty { "/" } + (uri.rawQuery?.let { "?$it" } ?: "")
}

private data class RankedVisit(val favorite: Favorite, val count: Int, val latest: Long)

internal fun mostVisited(
    history: List<HistoryItem>,
    favorites: List<Favorite>,
    privateTab: Boolean,
    now: Long = System.currentTimeMillis(),
): List<Favorite> {
    if (privateTab) return emptyList()
    val excluded = favorites.mapNotNullTo(mutableSetOf()) { visitAddress(it.url) }
    val window = (now - VISIT_WINDOW_MS)..now
    return history.mapNotNull { row ->
        val url = visitAddress(row.url) ?: return@mapNotNull null
        if (url in excluded || url.toByteArray().size > 4096 || row.visitedAtMs !in window) null
        else url to row
    }.groupBy({ it.first }, { it.second }).mapNotNull { (url, rows) ->
        val newest = rows.maxBy { it.visitedAtMs }
        val title = listOf(newest.title, url, URI(url).host).firstOrNull {
            it.isNotBlank() && it.toByteArray().size <= 256
        } ?: return@mapNotNull null
        val count = rows.sumOf { row -> 1 + row.earlierVisits.count { it in window } }
        RankedVisit(Favorite(title,url), count, newest.visitedAtMs)
    }.sortedWith(compareByDescending<RankedVisit> { it.count }.thenByDescending { it.latest }
        .thenBy { it.favorite.url }).take(10).map { it.favorite }
}
