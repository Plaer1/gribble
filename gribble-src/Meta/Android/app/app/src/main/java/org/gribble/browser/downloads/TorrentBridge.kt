package org.gribble.browser.downloads

import android.content.Context
import android.system.Os
import java.io.File
import org.gribble.browser.writeTrustRoots
import org.json.JSONObject

/** One lazy engine per browsing session. Only the native download queue calls it. */
internal class TorrentBridge(private val context: Context) : AutoCloseable {
    private var handle = 0L
    private var closed = false

    @Synchronized
    fun request(input: JSONObject): JSONObject {
        if (closed) return errorResponse("The download session has ended.")
        if (!available) return errorResponse("Torrent support could not be loaded.")
        if (handle == 0L) {
            try {
                installTrustRoots(context)
            } catch (_: Exception) {
                return errorResponse("Could not load Android trust roots.")
            }
            handle = nativeCreate()
        }
        if (handle == 0L) return errorResponse("Could not start the torrent engine.")
        return decode(nativeRequest(handle, input.toString().encodeToByteArray()))
    }

    @Synchronized
    override fun close() {
        closed = true
        if (handle != 0L) {
            nativeDestroy(handle)
            handle = 0L
        }
    }

    companion object {
        init { System.loadLibrary("gribble-appearance") }

        // Static OpenSSL uses default verify paths, which do not include Android's trust store.
        private var rootsInstalled = false

        @Synchronized
        private fun installTrustRoots(context: Context) {
            if (rootsInstalled) return
            val pem = File(context.noBackupFilesDir, "torrent-issuers.pem")
            val temp = File.createTempFile("issuers-", ".tmp", pem.parentFile)
            try {
                writeTrustRoots(temp)
                Os.rename(temp.absolutePath, pem.absolutePath)
                Os.setenv("SSL_CERT_FILE", pem.absolutePath, true)
                rootsInstalled = true
            } finally {
                temp.delete()
            }
        }

        val available by lazy {
            try {
                System.loadLibrary("gribble-torrent")
                true
            } catch (_: UnsatisfiedLinkError) {
                false
            }
        }

        fun plan(input: JSONObject): JSONObject = decode(nativePlan(input.toString().encodeToByteArray()))

        fun retryDelayMs(base: Int, retries: Int): Int =
            nativeRetryDelayMs(base.coerceIn(0, 60_000), retries.coerceIn(0, 255))

        private fun decode(bytes: ByteArray?): JSONObject =
            if (bytes == null) errorResponse("The native downloader could not process this request.")
            else JSONObject(bytes.decodeToString())

        private fun errorResponse(message: String) = JSONObject().put("ok", false).put("error", message)

        @JvmStatic private external fun nativePlan(input: ByteArray): ByteArray?
        @JvmStatic private external fun nativeRetryDelayMs(base: Int, retries: Int): Int
        @JvmStatic private external fun nativeCreate(): Long
        @JvmStatic private external fun nativeDestroy(handle: Long)
        @JvmStatic private external fun nativeRequest(handle: Long, input: ByteArray): ByteArray?
    }
}
