package org.gribble.browser.engine

import androidx.compose.runtime.*
import org.gribble.renderercheck.LiveSurface
import org.json.JSONArray

/** The native tab owns its log. Android retains only the latest requested snapshot. */
internal class NativeRequestLog {
    var rows by mutableStateOf(emptyList<GribbleFilter.Entry>())
        private set
    var dropped by mutableLongStateOf(0L)
        private set
    var failed by mutableStateOf(false)
        private set
    var busy by mutableStateOf(false)
        private set
    private var requested = false
    private var owner: LiveSurface? = null

    fun release() {
        owner = null
        requested = false
        rows = emptyList()
        dropped = 0
        failed = false
        busy = false
    }

    fun sync(view: LiveSurface?, enabled: Boolean, refresh: Boolean = false, since: Long? = null) {
        if (view == null) return
        if (!refresh && since == null && requested == enabled && !failed) return
        owner = view
        if (!enabled || since != null) {
            rows = emptyList()
            dropped = 0
        }
        busy = true
        failed = false
        val sent = view.requestLog(enabled,since) { ok, lost, data ->
            if (view !== owner) return@requestLog
            busy = false
            val parsed = if (ok) runCatching { decode(data) }.getOrNull() else null
            failed = parsed == null
            rows = if (enabled) parsed.orEmpty() else emptyList()
            dropped = if (enabled && !failed) lost else 0
        }
        if (sent) requested = enabled else {
            busy = false
            failed = true
        }
    }

    companion object {
        // Values follow LibWebCommon/ContentBlockingLogTransport.h.
        private val kinds = listOf("document","subdocument","script","image","stylesheet","font","media","xhr","other")
        private val decisions = listOf("Blocked","Redirected","Rewritten","Allowed by rule","Allowed")
        private fun host(value: String) = value.also {
            require(it.length <= 255 && it.none { c -> c.isWhitespace() || c in "/@?#\\%" })
            require(':' !in it || (it.startsWith('[') && it.endsWith(']')))
        }
        internal fun decode(data: JSONArray): List<GribbleFilter.Entry> {
            require(data.length() <= 200)
            return List(data.length()) { index ->
                val row = data.getJSONArray(data.length()-1-index)
                require(row.length()==5)
                val destination = host(row.getString(1))
                require(destination.isNotEmpty())
                GribbleFilter.Entry(host(row.getString(0)),destination,kinds[row.getInt(2)],
                    decisions[row.getInt(3)],row.getLong(4))
            }
        }
    }
}
