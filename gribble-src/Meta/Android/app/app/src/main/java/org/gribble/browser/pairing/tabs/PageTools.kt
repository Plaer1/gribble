package org.gribble.browser.pairing.tabs

import android.net.Uri
import android.webkit.WebView
import androidx.webkit.JavaScriptReplyProxy
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import java.util.UUID
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.withTimeoutOrNull
import org.gribble.browser.pairing.client.PairingFailure
import org.json.JSONObject

/** Only the isolated world's main-frame object can open this document channel.
 * All commands are data. The injected program is fixed and never interpolated. */
internal class PageTools private constructor() {
    companion object {
        val methods = setOf("page.inspect", "page.click", "page.type")
        fun supported() = runCatching {
            WebViewFeature.isFeatureSupported(WebViewFeature.JS_INJECTION_IN_FRAME_AND_WORLD) &&
                WebViewFeature.isFeatureSupported(WebViewFeature.WEB_MESSAGE_LISTENER)
        }.getOrDefault(false)

        fun install(view: WebView): PageTools? = runCatching {
            val tools = PageTools()
            val world = WebViewCompat.getExecutionWorld(view, "org.gribble.pairing.v1")
            val origins = setOf("*")
            WebViewCompat.addWebMessageListener(view, "gribbleDocument", origins, world) {
                    source, message, origin, main, port ->
                if (main && source === view && origin.scheme == "https")
                    message.data?.let { tools.receive(view, origin, port, it) }
            }
            WebViewCompat.addJavaScriptOnEvent(view, PAGE_PROGRAM,
                WebViewCompat.INJECTION_EVENT_DOCUMENT_END, origins, world)
            tools
        }.getOrNull()
    }

    private var channel: JavaScriptReplyProxy? = null
    private var origin: Uri? = null
    private var request: String? = null
    private var pending: CompletableDeferred<JSONObject>? = null

    fun invalidate() {
        channel = null
        origin = null
        pending?.completeExceptionally(PairingFailure("stale_target"))
    }

    private fun sameOrigin(view: WebView, source: Uri): Boolean {
        val url = view.url?.let { Uri.parse(it) } ?: return false
        return url.scheme == "https" && url.host != null && url.host == source.host &&
            url.userInfo == null && url.port.let { if (it < 0) 443 else it } ==
            source.port.let { if (it < 0) 443 else it }
    }

    fun ready(view: WebView) = channel != null && origin?.let { sameOrigin(view, it) } == true

    private fun receive(view: WebView, source: Uri, port: JavaScriptReplyProxy, data: String) {
        if (!sameOrigin(view, source)) return
        if (data == "ready") {
            if (channel !== port) invalidate()
            channel = port
            origin = source
            return
        }
        if (port !== channel || pending == null || data.length > 65536) return
        val reply = runCatching { JSONObject(data) }.getOrNull() ?: return
        if (reply.optString("id") == request) pending?.complete(reply)
    }

    suspend fun run(view: WebView, command: JSONObject, validate: () -> Unit): JSONObject {
        validate()
        val port = channel?.takeIf { ready(view) } ?: throw PairingFailure("unsupported")
        val params = command.getJSONObject("params")
        val method = command.getString("method")
        val id = UUID.randomUUID().toString()
        val message = JSONObject().put("id", id).put("method", method).put("url", view.url)
            .put("deadline", command.getLong("deadline")).put("document", params.getString("document"))
        for (key in listOf("element", "text", "cursor")) if (params.has(key)) message.put(key, params.getString(key))
        if (pending != null) throw PairingFailure("failed")
        val deferred = CompletableDeferred<JSONObject>()
        request = id
        pending = deferred
        try {
            validate()
            port.postMessage(message.toString())
            val reply = withTimeoutOrNull(4000) { deferred.await() } ?: throw PairingFailure("unknown_outcome")
            validate()
            if (channel !== port || !ready(view)) throw PairingFailure("stale_target")
            if (reply.has("error")) throw PairingFailure(reply.getString("error"))
            val result = reply.getJSONObject("result")
            if (method == "page.inspect") {
                if (result.getJSONArray("nodes").length() > 256) throw PairingFailure("failed")
                result.put("tab", params.getString("tab")).put("document", params.getString("document"))
                    .put("url", view.url).put("title", view.title.orEmpty().take(512).dropLastWhile { it.isHighSurrogate() })
                if (result.toString().toByteArray().size > 65536) throw PairingFailure("failed")
            }
            return result
        } finally {
            request = null
            pending = null
        }
    }
}
