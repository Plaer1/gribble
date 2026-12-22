package org.gribble.browser.engine

import org.gribble.browser.nativeAddress
import org.json.JSONArray

/** The cursor and addresses are the only persisted parts of a Hub history. */
internal fun navigationHistory(value: JSONArray?, address: String): JSONArray? {
    if (value == null || value.length()!=2) return null
    val cursor = value.opt(0) as? Int ?: return null
    val urls = value.optJSONArray(1) ?: return null
    if (urls.length() !in 2..32 || cursor !in 0 until urls.length() || urls.opt(cursor)!=address) return null
    for (i in 0 until urls.length()) {
        val url = urls.opt(i) as? String ?: return null
        if (!url.startsWith("https://") || nativeAddress(url)!=url) return null
    }
    return value.takeIf { it.toString().toByteArray().size <= 24576 }
}

/** Keep the current page (an open tab), even if its past visits were removed. */
internal fun JSONArray.excluding(removed: org.gribble.browser.data.HistoryRemoval): JSONArray? {
    val cursor = getInt(0)
    val urls = getJSONArray(1)
    val kept = JSONArray()
    var position = 0
    for (i in 0 until urls.length()) {
        val url = urls.getString(i)
        if (i == cursor) position = kept.length()
        else if (removed.matches(url)) continue
        kept.put(url)
    }
    return if (kept.length() < 2) null else JSONArray().put(position).put(kept)
}
