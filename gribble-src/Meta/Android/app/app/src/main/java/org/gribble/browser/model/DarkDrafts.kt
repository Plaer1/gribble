package org.gribble.browser.model

import androidx.compose.runtime.*
import org.gribble.browser.data.ThemeProfile

// Kept by the browser ViewModel only for the open Settings session. Rule files
// and profile CSS can exceed Android's saved-state transaction size.
internal class DarkDrafts {
    data class TextEdit(val original: String, val value: String, val error: String? = null)

    private val edits = mutableStateMapOf<String,TextEdit>()
    var fixKey by mutableStateOf("darkSites")
    var profile by mutableStateOf<ProfileEdit?>(null)
    var pendingCss: String? = null
    val unsaved get() = edits.keys.toList()

    operator fun get(key: String) = edits[key]

    fun edit(key: String, saved: String, text: String) {
        if (text == saved) edits.remove(key)
        else edits[key] = TextEdit(edits[key]?.original ?: saved,text)
    }

    fun reject(key: String, message: String) {
        edits[key]?.let { edits[key] = it.copy(error=message) }
    }

    fun cancel(key: String) { edits.remove(key) }

    fun clear() {
        edits.clear()
        profile=null
        pendingCss=null
        fixKey="darkSites"
    }
}

internal class ProfileEdit(val draft: ThemeProfile, host: String?, val source: String) {
    private val initialSites = if (draft.index<0 && !draft.preset) host.orEmpty() else draft.patterns
    var label by mutableStateOf(draft.name)
    var sites by mutableStateOf(initialSites)
    var colors by mutableStateOf(draft.theme)
    var copied by mutableStateOf(draft.presetId)
    var error by mutableStateOf("")
    var deleting by mutableStateOf(false)
    var discarding by mutableStateOf(false)
    val changed get() = label!=draft.name || sites!=initialSites || colors!=draft.theme || copied!=draft.presetId
}
