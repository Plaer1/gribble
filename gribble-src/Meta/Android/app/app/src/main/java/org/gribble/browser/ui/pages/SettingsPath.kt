package org.gribble.browser.ui.pages

import androidx.compose.foundation.ScrollState
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.listSaver

internal class SettingsEntry(
    val panel: Panel,
    val title: String = "",
    query: String? = null,
    scrollY: Int = 0,
    resultIndex: Int = 0,
    resultOffset: Int = 0,
    positioned: Boolean = false
) {
    val scroll = ScrollState(scrollY)
    val destination = Destination(title,scroll,positioned)
    var query by mutableStateOf(query)
        private set
    var results by mutableStateOf(LazyListState(resultIndex,resultOffset))
        private set

    fun type(text: String) {
        if (text == query) return
        query = text
        results = LazyListState()
    }
}

internal class SettingsPath(initial: SettingsEntry) {
    private val entries = mutableStateListOf(initial)
    val current get() = entries.last()

    fun open(panel: Panel, title: String = "") {
        val entry = SettingsEntry(panel,title)
        if (current.query == null && current.panel == panel && current.title == title) {
            entries[entries.lastIndex] = entry
        } else push(entry)
    }

    private fun push(entry: SettingsEntry) {
        if (entries.size == 24) entries.removeAt(1)
        entries.add(entry)
    }

    fun search() {
        if (current.query == null) push(SettingsEntry(current.panel,query=""))
    }

    fun back(): Boolean {
        if (entries.size == 1) return false
        entries.removeAt(entries.lastIndex)
        return true
    }

    // Preserve positions across activity recreation without keeping whole panels composed.
    fun snapshot() = entries.flatMap {
        listOf(it.panel.name,it.title,it.query!=null,it.query.orEmpty(),it.scroll.value,
            it.results.firstVisibleItemIndex,it.results.firstVisibleItemScrollOffset,it.destination.positioned)
    }

    companion object {
        fun restore(values: List<Any>): SettingsPath {
            val entries = values.chunked(8).map {
                SettingsEntry(Panel.valueOf(it[0] as String), it[1] as String,
                    if (it[2] as Boolean) it[3] as String else null,
                    it[4] as Int,it[5] as Int,it[6] as Int,it[7] as Boolean)
            }
            return SettingsPath(entries.first()).apply { entries.drop(1).forEach(::push) }
        }

        val saver = listSaver<SettingsPath,Any>(save={ it.snapshot() }, restore={ restore(it) })
    }
}
