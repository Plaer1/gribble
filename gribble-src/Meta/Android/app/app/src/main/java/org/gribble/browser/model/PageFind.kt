package org.gribble.browser.model

import androidx.compose.runtime.*
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** A Find request belongs to one loaded tab. Query text never leaves the browser. */
internal class PageFind(private val model: BrowserModel) {
    private var owner = -1
    private var revision = 0
    private var pending: Job? = null
    var visible by mutableStateOf(false)
        private set
    var query by mutableStateOf("")
        private set
    var matchCase by mutableStateOf(false)
        private set
    var count by mutableStateOf<Int?>(null)
        private set
    var index by mutableIntStateOf(0)
        private set
    val available get() = model.activeTab?.let {
        it.url.isNotBlank() && !it.isLoading && (!it.native || model.engine.nativeTab?.ready == true)
    } == true
    val canMove get() = (count ?: 0) > 0

    fun open() {
        if (!available || visible) return
        owner = model.activeTabId
        model.showMenu = false
        model.picking = null
        model.pickingImage = false
        model.addressFocus(false)
        visible = true
    }

    fun close() {
        if (!visible) return
        visible = false
        revision++
        pending?.cancel()
        model.engine.findClear(owner)
        owner = -1
        query = ""
        matchCase = false
        count = null
        index = 0
    }

    fun edit(text: String) {
        if (!visible || text.length > 2048) return
        query = text
        pending?.cancel()
        val request = ++revision
        count = null
        index = 0
        if (text.isEmpty()) {
            model.engine.findClear(owner)
            return
        }
        pending = model.viewModelScope.launch {
            delay(120)
            if (request != revision || owner != model.activeTabId) return@launch
            val started = model.engine.find(text,owner,matchCase) { position,total ->
                if (request == revision && owner == model.activeTabId && visible) {
                    index = position
                    count = total
                }
            }
            if (!started) count = -1
        }
    }

    fun toggleCase() {
        if (!visible || model.activeTab?.native != true) return
        matchCase = !matchCase
        edit(query)
    }

    fun move(forward: Boolean) {
        if (!visible || !canMove || owner != model.activeTabId) return
        if (forward) model.engine.findNext(owner) else model.engine.findPrev(owner)
    }
}
