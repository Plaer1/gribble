package org.gribble.browser.engine

import kotlinx.coroutines.flow.MutableStateFlow

/** WebView can intercept a subresource before it posts onPageStarted to the UI thread. */
internal class PageRequests {
    class Document(val address: String, val blocks: MutableStateFlow<Int> = MutableStateFlow(0))
    @Volatile var current = Document("")
        private set
    private var pending = false

    private var awaitingMainRequest = false

    @Synchronized fun intercept(address: String) {
        if (awaitingMainRequest && current.address == address) {
            awaitingMainRequest = false
            return
        }
        prepare(address)
    }

    @Synchronized fun prepare(address: String) {
        awaitingMainRequest = false
        current = Document(address)
        pending = true
    }

    @Synchronized fun started(address: String): Document? {
        if (pending && address == "about:blank" && current.address != address) return null
        awaitingMainRequest = !pending
        if (!pending || current.address != address) current = Document(address)
        pending = false
        return current
    }

    @Synchronized fun finished() {
        awaitingMainRequest = false
    }

    @Synchronized fun history(address: String) {
        if (!pending) current = Document(address,current.blocks)
    }
}
