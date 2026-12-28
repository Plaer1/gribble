package org.gribble.browser.engine

import android.content.ContentValues
import android.net.Uri
import android.os.Environment
import android.os.SystemClock
import android.provider.MediaStore
import android.view.MotionEvent
import android.webkit.WebView
import android.widget.Toast
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.webkit.JavaScriptReplyProxy
import androidx.webkit.WebMessageCompat
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import kotlinx.coroutines.*
import org.gribble.browser.uiText
import org.json.JSONObject
import java.util.UUID

// A page may offer metadata only. Read one exact-sized chunk per native
// request after consent. Never reuse a port across documents or accept paths.
private const val MAX_DOWNLOAD = 512L * 1024 * 1024

internal class BlobDownloads(private val scope: CoroutineScope) {
    var pending by mutableStateOf<Transfer?>(null)
        private set

    fun install(view: WebView, tracker: PageRequests, foreground: () -> Boolean, active: () -> Boolean) {
        if (!listOf(WebViewFeature.WEB_MESSAGE_LISTENER, WebViewFeature.WEB_MESSAGE_ARRAY_BUFFER,
                WebViewFeature.DOCUMENT_START_SCRIPT).all(WebViewFeature::isFeatureSupported)) return
        var gesture: PageRequests.Document? = null
        var until = 0L
        view.setOnTouchListener { _, event ->
            if (event.actionMasked == MotionEvent.ACTION_DOWN || event.actionMasked == MotionEvent.ACTION_UP) {
                gesture = tracker.current
                until = SystemClock.uptimeMillis() + 5000
            }
            false
        }
        val origins = setOf("*")
        WebViewCompat.addWebMessageListener(view, "gribbleBlobDownload", origins) { source, message, origin, main, port ->
            if (!main || source !== view || origin.scheme != "https" || !active()) return@addWebMessageListener
            if (message.type == WebMessageCompat.TYPE_ARRAY_BUFFER) {
                pending?.takeIf { it.view === view && it.port === port }?.receive(message)
                return@addWebMessageListener
            }
            val text = message.data?.takeIf { it.length <= 4096 } ?: return@addWebMessageListener
            val offer = runCatching { JSONObject(text) }.getOrNull() ?: return@addWebMessageListener
            val id = runCatching { UUID.fromString(offer.getString("id")).toString() }.getOrNull() ?: return@addWebMessageListener
            if (offer.has("end") || offer.has("error")) {
                pending?.takeIf { it.view === view && it.port === port }?.end(id, offer.optBoolean("end"))
                return@addWebMessageListener
            }
            val page = Uri.parse(view.url ?: return@addWebMessageListener)
            if (pending != null || !foreground() || !view.isShown || gesture !== tracker.current ||
                SystemClock.uptimeMillis() > until || page.scheme != "https" || page.host == null ||
                origin.host != page.host || (if (origin.port < 0) 443 else origin.port) != (if (page.port < 0) 443 else page.port)) return@addWebMessageListener
            val length = offer.optLong("size",-2)
            if (length !in -1L..MAX_DOWNLOAD) {
                runCatching { port.postMessage(JSONObject().put("id",id).toString()) }
                Toast.makeText(view.context,uiText("Could not start download"),Toast.LENGTH_LONG).show()
                return@addWebMessageListener
            }
            val document = tracker.current
            gesture = null
            val name = downloadName(offer.optString("name"))
            pending = Transfer(view, port, id, origin.toString(), name, length) {
                active() && tracker.current === document && view.url == page.toString()
            }.also { it.expire() }
        }
        WebViewCompat.addDocumentStartJavaScript(view, SceneAssets.read(view.context,"blob-download.js"), origins)
    }

    fun cancel(view: WebView? = null) {
        pending?.takeIf { view == null || view === it.view }?.cancel()
    }

    inner class Transfer(
        val view: WebView, val port: JavaScriptReplyProxy, private val id: String,
        val origin: String, val name: String, val size: Long, private val current: () -> Boolean,
    ) {
        var progress by mutableStateOf<Float?>(null)
            private set
        private var next: CompletableDeferred<ByteArray>? = null
        private var job: Job? = null
        fun expire() {
            job = scope.launch { delay(110000); release() }
        }
        fun receive(message: WebMessageCompat) {
            val waiting = next ?: return
            if (current() && !waiting.isCompleted) waiting.complete(message.arrayBuffer)
        }
        fun end(token: String, success: Boolean) {
            if (id != token || !current()) return
            if (success && size < 0) next?.complete(ByteArray(0))
            else next?.completeExceptionally(IllegalStateException("Page download failed"))
        }
        private fun release() {
            if (pending !== this) return
            pending = null
            runCatching { port.postMessage(JSONObject().put("id",id).toString()) }
        }
        fun cancel() {
            job?.cancel()
            release()
        }
        fun start() {
            if (pending !== this || progress != null) return
            if (!current()) return cancel()
            job?.cancel()
            progress = 0f
            job = scope.launch {
                try {
                    save()
                    Toast.makeText(view.context,uiText("Downloads") + " · " + name,Toast.LENGTH_SHORT).show()
                } catch (error: CancellationException) {
                    if (error !is TimeoutCancellationException) throw error
                    Toast.makeText(view.context,uiText("Could not start download"),Toast.LENGTH_LONG).show()
                } catch (_: Exception) {
                    Toast.makeText(view.context,uiText("Could not start download"),Toast.LENGTH_LONG).show()
                } finally {
                    release()
                }
            }
        }

        private suspend fun read(offset: Long, count: Int): ByteArray {
            check(current() && pending === this)
            val reply = CompletableDeferred<ByteArray>()
            next = reply
            try {
                port.postMessage(JSONObject().put("id", id).put("offset", offset).put("count", count).toString())
                return withTimeout(15000) { reply.await() }.also {
                    check(it.size <= count && (size < 0 || it.size == count))
                }
            } finally {
                next = null
            }
        }

        private suspend fun save() {
            val resolver = view.context.contentResolver
            withContext(Dispatchers.IO) {
                val values = ContentValues().apply {
                    put(MediaStore.MediaColumns.DISPLAY_NAME, name)
                    put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS)
                    val extension = name.substringAfterLast('.', "").lowercase()
                    val type = android.webkit.MimeTypeMap.getSingleton().getMimeTypeFromExtension(extension)
                    put(MediaStore.MediaColumns.MIME_TYPE, type ?: "application/octet-stream")
                    put(MediaStore.MediaColumns.IS_PENDING, 1)
                }
                val uri = checkNotNull(resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values))
                var published = false
                try {
                    checkNotNull(resolver.openOutputStream(uri)).use { output ->
                        var offset = 0L
                        while (size < 0 || offset < size) {
                            val count = if (size < 0) 128 * 1024 else minOf(size - offset, 128L * 1024).toInt()
                            val bytes = withContext(Dispatchers.Main.immediate) {
                                if (size > 0) progress = offset.toFloat() / size
                                read(offset, count)
                            }
                            if (bytes.isEmpty()) break
                            check(offset + bytes.size <= MAX_DOWNLOAD)
                            output.write(bytes)
                            offset += bytes.size
                        }
                    }
                    withContext(Dispatchers.Main.immediate) { check(current() && pending === this@Transfer) }
                    ensureActive()
                    values.clear()
                    values.put(MediaStore.MediaColumns.IS_PENDING, 0)
                    check(resolver.update(uri, values, null, null) == 1)
                    published = true
                } finally {
                    if (!published) resolver.delete(uri, null, null)
                }
            }
        }
    }
}
