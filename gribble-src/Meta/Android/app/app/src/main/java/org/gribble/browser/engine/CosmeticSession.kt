package org.gribble.browser.engine

import android.webkit.WebView
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject

/** One document and filter configuration. A console signal can only request another bounded read. */
internal class CosmeticSession(
    private val view: WebView, private val url: String, private val ignore: Boolean,
    private val scope: CoroutineScope, private val current: (CosmeticSession) -> Boolean
) {
    private val signal = "gribble-cosmetic-" + java.util.UUID.randomUUID()
    private val guard = "if (location.href !== ${JSONObject.quote(url)}) return;"
    private val active = "$guard if (globalThis.gribbleCosmetics?.signal !== '$signal') return;"
    private var busy = true
    private var dirty = false

    fun start() {
        val watch = SceneAssets.read(view.context,"cosmetic-watch.js")
        view.evaluateJavascript("(() => { $guard return ($watch)('$signal',${!ignore}); })()", ::render)
        scope.launch {
            val resources = withContext(Dispatchers.Default) {
                GribbleFilter.ready()
                GribbleFilter.pageResources(url.toByteArray())
            } ?: return@launch
            if (!current(this@CosmeticSession)) return@launch
            val procedural = resources[1].decodeToString()
            if (procedural.isNotEmpty() && procedural != "[]") {
                val evaluator = SceneAssets.read(view.context,"procedural-filters.js")
                view.evaluateJavascript("""
                    (() => {
                        $active
                        globalThis.gribbleCosmetics.stopProcedural = ($evaluator)(${JSONObject.quote(procedural)});
                    })()
                """.trimIndent(),null)
            }
            val script = resources[0].decodeToString()
            if (script.isNotEmpty()) {
                // Reconfiguration and repeated page-finished callbacks must not stack hooks.
                val key = JSONObject.quote("gribble-scriptlets-" + script.hashCode())
                view.evaluateJavascript("(() => { $active if (window[$key]) return; window[$key] = true;\n$script\n})()",null)
            }
        }
    }

    fun receive(message: String): Boolean {
        if (message != signal) return false
        dirty = true
        if (!busy) read()
        return true
    }

    private fun read() {
        if (!current(this)) return
        dirty = false
        busy = true
        view.evaluateJavascript("(() => { $active return globalThis.gribbleCosmetics.keys(); })()", ::render)
    }

    private fun render(result: String?) {
        if (!current(this) || result == null || result == "null") return
        scope.launch {
            val css = withContext(Dispatchers.Default) {
                if (result.length > 1024*1024) return@withContext null
                val keys = runCatching { JSONArray(result) }.getOrNull() ?: return@withContext null
                GribbleFilter.css(url,keys.optString(0),keys.optString(1),ignore)
            }
            if (!current(this@CosmeticSession)) return@launch
            if (css != null) view.evaluateJavascript("""
                (() => {
                    $active
                    const rules = ${JSONObject.quote(css)};
                    let style = document.querySelector('style[data-gribble-filter]');
                    if (!rules) { style?.remove(); return; }
                    if (style?.textContent === rules) return;
                    if (!style) {
                        style = document.createElement('style');
                        style.dataset.gribbleFilter = '';
                        (document.head || document.documentElement).append(style);
                    }
                    style.textContent = rules;
                })()
            """.trimIndent(),null)
            delay(350)
            busy = false
            if (dirty) read()
        }
    }

    companion object {
        fun clear(view: WebView, url: String) {
            view.evaluateJavascript("""
                (() => {
                    if (location.href !== ${JSONObject.quote(url)}) return;
                    globalThis.gribbleCosmetics?.stop();
                    document.querySelector('style[data-gribble-filter]')?.remove();
                })()
            """.trimIndent(),null)
        }
    }
}
