package org.gribble.browser.pairing.tabs

import android.os.Looper
import android.webkit.WebView
import java.net.URI
import java.util.UUID
import kotlin.math.roundToInt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.engine.PageRequests
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.pairing.client.PairingFailure
import org.json.JSONArray
import org.json.JSONObject

/** Main-thread handles scoped to one model and enrollment. Never expose Compose IDs. */
class PairingTabs(private val model: BrowserModel, private val downloadEnabled: Boolean = false) {
    val capabilities = setOf("tabs.list", "tabs.create", "tabs.activate", "tabs.close", "page.navigate", "page.scroll") +
        if (PageTools.supported()) PageTools.methods else emptySet()
    private val engine get() = model.engine
    private class Handle {
        val tab = UUID.randomUUID().toString()
        var document = UUID.randomUUID().toString()
        var identity: PageRequests.Document? = null
        fun update(current: PageRequests.Document?) {
            if (identity !== current) {
                identity = current
                document = UUID.randomUUID().toString()
            }
        }
    }
    private val handles = mutableMapOf<Int, Handle>()
    private var owner: String? = null
    private var revision = -1L

    private fun allowed(url: String) = url.length <= 8192 && runCatching {
        val uri = URI(url)
        uri.scheme == "https" && !uri.host.isNullOrEmpty() && uri.rawUserInfo == null &&
            uri.port in -1..65535 && uri.port != 0
    }.getOrDefault(false)

    private fun eligible(t: Tab) = !t.native && !t.isPrivate && allowed(t.url) &&
        (t.sleeping || engine.pairingDocument(t.id) != null)

    private fun stale(): Nothing = throw PairingFailure("stale_target")

    private fun target(binding: String, tab: String): Tab {
        if (owner != binding) stale()
        return model.tabs.firstOrNull { handles[it.id]?.tab == tab && eligible(it) } ?: stale()
    }

    fun requireDocument(binding: String, tab: String, document: String, policy: Long = revision): WebView {
        check(Looper.myLooper() == Looper.getMainLooper())
        if (policy != revision) stale()
        val t = target(binding, tab)
        val h = handles.getValue(t.id)
        if (t.sleeping || h.document != document || h.identity == null ||
            h.identity !== engine.pairingDocument(t.id)) stale()
        return engine.webViewForTab(t.id) ?: stale()
    }

    private fun describe(t: Tab): JSONObject {
        val current = if (t.sleeping) null else engine.pairingDocument(t.id) ?: stale()
        val h = handles.getOrPut(t.id) { Handle() }
        h.update(current)
        val methods = JSONArray().put("tabs.activate").put("tabs.close")
        if (current != null) {
            methods.put("page.navigate").put("page.scroll")
            if (engine.pageTools(t.id) != null) PageTools.methods.forEach { methods.put(it) }
            if (downloadEnabled) methods.put("downloads.start")
        }
        val title = t.title.take(512).dropLastWhile { it.isHighSurrogate() }
        return JSONObject().put("tab", h.tab).put("document", h.document)
            .put("url", t.url).put("title", title).put("capabilities", methods)
    }

    // Await the actual commit instead of returning the previous document or the
    // requested URL. The relay bounds this wait by the command deadline.
    private suspend fun committed(id: Int, permitted: () -> Boolean): JSONObject {
        repeat(300) {
            val t = model.tabs.firstOrNull { it.id == id } ?: stale()
            if (t.isPrivate || t.native || t.sleeping || !allowed(t.url)) stale()
            if (engine.pairingDocument(id) != null) {
                if (!permitted()) throw PairingFailure("denied")
                return describe(t)
            }
            delay(50)
        }
        throw PairingFailure("unknown_outcome")
    }

    @Suppress("DEPRECATION") // WebView scale converts CSS pixels to device pixels.
    suspend fun dispatch(command: JSONObject, permitted: () -> Boolean): JSONObject =
        withContext(Dispatchers.Main.immediate) {
            val binding = command.getString("binding")
            val policy = command.getLong("policy")
            val method = command.getString("method")
            val params = command.getJSONObject("params")
            fun guard() {
                if (!permitted()) throw PairingFailure("denied")
            }
            fun destination() = params.getString("url").also {
                if (!allowed(it)) throw PairingFailure("denied")
            }
            guard()
            if (method !in capabilities) throw PairingFailure("unsupported")
            if (binding != owner || revision != policy) {
                revision = policy
                handles.clear()
                owner = binding
            }
            if ("page.inspect" in capabilities) engine.enablePageTools()
            handles.keys.retainAll(model.tabs.map { it.id }.toSet())
            val result = when (method) {
                "tabs.list" -> {
                    val tabs = JSONArray()
                    var budget = 64 * 1024 - 16
                    for (t in model.tabs) {
                        if (!eligible(t)) continue
                        val row = describe(t)
                        budget -= row.toString().toByteArray().size + 1
                        if (budget < 0) throw PairingFailure("failed")
                        tabs.put(row)
                    }
                    JSONObject().put("tabs", tabs)
                }
                "tabs.create" -> {
                    if (model.privateSession || model.activeTab?.isPrivate == true) throw PairingFailure("denied")
                    val url = destination()
                    val previous = model.tabs.map { it.id }.toSet()
                    guard()
                    model.newTab(url, isPrivate = false, stackId = 0, gribble = false)
                    val id = model.tabs.singleOrNull { it.id !in previous }?.id ?: throw PairingFailure("failed")
                    committed(id, permitted)
                }
                else -> {
                    val tab = params.getString("tab")
                    guard()
                    val t = target(binding, tab)
                    when (method) {
                        "tabs.activate" -> {
                            model.selectTab(t.id)
                            committed(t.id, permitted)
                        }
                        "tabs.close" -> {
                            if (model.settings.confirmTabs && (model.settings.confirmCount.toIntOrNull() ?: 10) <= 1)
                                throw PairingFailure("denied")
                            model.closeTab(t.id)
                            if (model.tabs.any { it.id == t.id }) throw PairingFailure("unknown_outcome")
                            handles.remove(t.id)
                            JSONObject().put("ok", true)
                        }
                        "page.navigate" -> {
                            if (t.sleeping) throw PairingFailure("needs_foreground")
                            if (!engine.load(destination(), t.id)) throw PairingFailure("failed")
                            committed(t.id, permitted)
                        }
                        "page.inspect", "page.type", "page.click" -> {
                            val document = params.getString("document")
                            val view = requireDocument(binding, tab, document, policy)
                            val tools = engine.pageTools(t.id) ?: throw PairingFailure("unsupported")
                            tools.run(view, command) {
                                guard()
                                if (requireDocument(binding, tab, document, policy) !== view) stale()
                                if (model.activeTabId != t.id || !view.isShown || !view.hasWindowFocus())
                                    throw PairingFailure("needs_foreground")
                            }
                        }
                        "page.scroll" -> {
                            val view = requireDocument(binding, tab, params.getString("document"))
                            if (model.activeTabId != t.id || !view.isShown || !view.hasWindowFocus())
                                throw PairingFailure("needs_foreground")
                            val scale = view.scale
                            fun delta(key: String) = (params.getInt(key) * scale).roundToInt()
                            view.scrollBy(delta("x"), delta("y"))
                            requireDocument(binding, tab, params.getString("document"))
                            JSONObject().put("ok", true)
                        }
                        else -> throw PairingFailure("unsupported")
                    }
                }
            }
            guard()
            result
        }
}
