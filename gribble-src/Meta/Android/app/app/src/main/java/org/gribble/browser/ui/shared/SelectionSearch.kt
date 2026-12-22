package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import android.app.AlertDialog
import android.view.ActionMode
import android.webkit.WebView
import android.widget.Toast
import org.gribble.browser.data.selectedSearchProvider
import org.gribble.browser.engine.httpsOrigin
import org.gribble.browser.model.BrowserModel
import org.json.JSONTokener

// The page can change its selection. Show the exact query and destination
// for review before submitting it, and never read password controls.
internal const val READ_SELECTION = """(() => {
    const field = document.activeElement;
    if (field && field.tagName === 'INPUT' && field.type === 'password') return '';
    const text = field && ['INPUT','TEXTAREA'].includes(field.tagName) &&
        typeof field.selectionStart === 'number'
        ? field.value.slice(field.selectionStart, field.selectionEnd)
        : window.getSelection().toString();
    return text.length <= 4096 ? text.trim() : '';
})()"""

internal fun addSelectionSearch(context: android.content.Context, mode: ActionMode, view: WebView, model: BrowserModel, id: Int) {
    val tab = model.tabs.firstOrNull { it.id == id } ?: return
    val provider = model.settings.selectedSearchProvider(tab.isPrivate) ?: return
    if (!view.settings.javaScriptEnabled) return
    val background = model.settings.searchSelectionInBackground
    val itemId = org.gribble.browser.R.id.gribble_selection_search
    if (mode.menu.findItem(itemId) != null) return
    val item = mode.menu.add(0,itemId,0,uiText("Search with %1", provider.name))
    item.setShowAsAction(android.view.MenuItem.SHOW_AS_ACTION_ALWAYS)
    item.setOnMenuItemClickListener {
        val url = view.url
        fun current() = view.isAttachedToWindow && view.url == url &&
            model.engine.webViewForTab(id) === view &&
            model.settings.selectedSearchProvider(tab.isPrivate) == provider
        view.evaluateJavascript(READ_SELECTION) { result ->
            if (!current()) return@evaluateJavascript
            val text = runCatching { JSONTokener(result).nextValue() as? String }.getOrNull()
            if (text.isNullOrBlank() || text.length > 4096) {
                Toast.makeText(view.context,uiText("Select up to 4096 characters of page text."),Toast.LENGTH_SHORT).show()
                return@evaluateJavascript
            }
            val request = provider.request(text)
            val site = httpsOrigin(request.address) ?: return@evaluateJavascript
            val target = if (background) "background tab" else "new tab"
            AlertDialog.Builder(context)
                .setTitle(uiText("Search with %1?", provider.name))
                .setMessage(uiText("Send to %1 in a %2\n\n%3", site, target, text))
                .setNegativeButton(android.R.string.cancel,null)
                .setPositiveButton(uiText("Search")) { _, _ ->
                    if (current()) {
                        mode.finish()
                        model.searchSelection(id, request, background)
                    }
                }.show()
        }
        true
    }
}
