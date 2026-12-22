// SPDX-License-Identifier: BSD-2-Clause
package org.gribble.browser.pairing.downloads

import org.gribble.browser.uiText
import android.app.Activity
import android.app.AlertDialog
import android.content.ContentValues
import android.os.Environment
import android.provider.MediaStore
import java.io.IOException
import java.util.UUID
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import kotlin.coroutines.resume
import kotlinx.coroutines.suspendCancellableCoroutine
import okhttp3.Call
import okhttp3.Callback
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import org.gribble.browser.pairing.client.PairingFailure
import org.gribble.browser.pairing.tabs.PairingTabs
import org.json.JSONObject

class PairingDownloads(private val activity: Activity, private val tabs: PairingTabs) {
    val capabilities = setOf("downloads.start", "downloads.status", "downloads.cancel")
    private val transfers = mutableMapOf<String, Transfer>()
    private var owner: Pair<String, Long>? = null

    // Main-thread registry. Only explicitly approved calls enter the queue.
    suspend fun dispatch(command: JSONObject, permitted: () -> Boolean): JSONObject {
        val binding = command.getString("binding")
        val policy = command.getLong("policy")
        val params = command.getJSONObject("params")
        if (!permitted() || binding.isBlank() || policy < 1) throw PairingFailure("denied")
        val current = binding to policy
        if (owner != current) {
            transfers.clear()
            owner = current
        }
        val method = command.getString("method")
        val handle: String
        val transfer: Transfer
        when (method) {
            "downloads.start" -> {
                if (transfers.size >= 4096) throw PairingFailure("denied")
                val tab = params.getString("tab")
                val document = params.getString("document")
                val target = tabs.requireDocument(binding, tab, document, policy)
                val raw = params.getString("url")
                if (raw.length > 8192 || raw.any { it == '\\' || it.isWhitespace() || it.isISOControl() } ||
                    !raw.startsWith("https://", true) && !raw.startsWith("http://", true) ||
                    raw.substringAfter("://").substringBefore('/').substringBefore('?').substringBefore('#').contains('@')
                ) throw PairingFailure("denied")
                val url = raw.toHttpUrlOrNull() ?: throw PairingFailure("denied")
                if (url.username.isNotEmpty() || url.password.isNotEmpty()) throw PairingFailure("denied")
                val name = url.pathSegments.last().replace(Regex("[^a-zA-Z0-9._-]"), "_").take(160)
                    .let { if (it.isEmpty() || it.startsWith('.')) "download$it" else it }
                val origin = url.newBuilder().encodedPath("/").query(null).fragment(null).build()
                if (!confirm(uiText("Save %1 from %2 to Downloads?", name, origin)) || !permitted() || owner != current)
                    throw PairingFailure("denied")
                if (tabs.requireDocument(binding, tab, document, policy) !== target) throw PairingFailure("stale_target")
                handle = UUID.randomUUID().toString()
                transfer = Transfer(activity.applicationContext.contentResolver, client.newCall(Request.Builder().url(url).build()), name)
                transfers[handle] = transfer
                transfer.start()
            }
            "downloads.status", "downloads.cancel" -> {
                handle = params.getString("download")
                transfer = transfers[handle] ?: throw PairingFailure("stale_target")
                if (method == "downloads.cancel") transfer.cancel()
            }
            else -> throw PairingFailure("unsupported")
        }
        if (!permitted()) throw PairingFailure("denied")
        return JSONObject().put("download", handle).put("state", transfer.status())
    }

    private suspend fun confirm(message: String): Boolean = suspendCancellableCoroutine { continuation ->
        if (activity.isFinishing || activity.isDestroyed || !activity.hasWindowFocus()) {
            continuation.resume(false)
            return@suspendCancellableCoroutine
        }
        val dialog = AlertDialog.Builder(activity)
            .setTitle(uiText("Open Clank download"))
            .setMessage(message)
            .setPositiveButton(uiText("Download")) { _, _ -> if (continuation.isActive) continuation.resume(true) }
            .setNegativeButton(android.R.string.cancel, null)
            .setOnDismissListener { if (continuation.isActive) continuation.resume(false) }
            .show()
        continuation.invokeOnCancellation { activity.runOnUiThread { dialog.dismiss() } }
    }

    // DownloadManager.remove can delete a completed file. Instead reserve a unique
    // pending MediaStore entry and give publication and cancellation one winner.
    private class Transfer(private val resolver: android.content.ContentResolver, private val call: Call, private val name: String) : Callback {
        private val state = AtomicReference("pending")
        fun start() = call.enqueue(this)
        fun status() = state.get().let { if (it == "publishing") "running" else it }

        fun cancel() {
            if (state.compareAndSet("pending", "cancelled") || state.compareAndSet("running", "cancelled"))
                call.cancel()
        }

        override fun onFailure(call: Call, e: IOException) {
            state.compareAndSet("pending", "failed")
        }

        override fun onResponse(call: Call, response: Response) {
            response.use {
                if (!state.compareAndSet("pending", "running")) return
                try {
                    check(it.code == 200)
                    val body = checkNotNull(it.body)
                    val values = ContentValues().apply {
                        put(MediaStore.MediaColumns.DISPLAY_NAME, name)
                        put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS)
                        put(MediaStore.MediaColumns.MIME_TYPE, "application/octet-stream")
                        put(MediaStore.MediaColumns.IS_PENDING, 1)
                    }
                    val uri = checkNotNull(resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values))
                    try {
                        val count = checkNotNull(resolver.openOutputStream(uri)).use { output ->
                            body.byteStream().copyTo(output, 65536)
                        }
                        check(body.contentLength() < 0 || count == body.contentLength())
                        if (!state.compareAndSet("running", "publishing")) return
                        values.clear()
                        values.put(MediaStore.MediaColumns.IS_PENDING, 0)
                        check(resolver.update(uri, values, null, null) == 1)
                        state.set("completed")
                    } finally {
                        if (state.get() != "completed") resolver.delete(uri, "${MediaStore.MediaColumns.IS_PENDING}=1", null)
                    }
                } catch (_: Exception) {
                    state.compareAndSet("running", "failed")
                    state.compareAndSet("publishing", "failed")
                }
            }
        }
    }

    private companion object {
        val client = OkHttpClient.Builder()
            .followRedirects(false)
            .retryOnConnectionFailure(false)
            .callTimeout(30, TimeUnit.MINUTES)
            .build()
    }
}
