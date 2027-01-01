package org.gribble.browser.downloads

import android.os.SystemClock
import java.io.File
import java.io.IOException
import java.time.ZonedDateTime
import java.time.format.DateTimeFormatter
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import org.json.JSONObject

private class TransientFailure(val wait: Long = 0) : IOException()
internal class TransferFailure(message: String) : Exception(message)

// No shared cookies, authentication cache or cross-origin redirects with
// credentials. WebView supplies a cookie snapshot only for the original URL.
private val client = OkHttpClient.Builder().followRedirects(false).followSslRedirects(false).build()

private fun Response.retryAfter(): Long {
    val value = header("Retry-After") ?: return 0
    val seconds = value.toLongOrNull()
    return if (seconds != null) seconds.coerceIn(0, 86400) * 1000 else runCatching {
        ZonedDateTime.parse(value, DateTimeFormatter.RFC_1123_DATE_TIME).toInstant().toEpochMilli() - System.currentTimeMillis()
    }.getOrDefault(0L).coerceIn(0L, 86_400_000L)
}

internal suspend fun Transfer.downloadHttp(
    partial: File, preferences: JSONObject, progress: (Long, Long, Long) -> Unit,
) {
    val retries = preferences.optInt("retryCount", 5).coerceIn(0, 10)
    val base = preferences.optInt("retryDelayMs", 1000).coerceIn(100, 60000)
    repeat(retries + 1) { attempt ->
        currentCoroutineContext().ensureActive()
        try {
            httpAttempt(partial, progress)
            return
        } catch (error: IOException) {
            currentCoroutineContext().ensureActive()
            if (attempt == retries) throw TransferFailure("Connection interrupted")
            val wait = maxOf((error as? TransientFailure)?.wait ?: 0L, TorrentBridge.retryDelayMs(base, attempt).toLong())
            delay(wait)
        }
    }
}

private suspend fun Transfer.httpAttempt(partial: File, progress: (Long, Long, Long) -> Unit) {
    var url = source.toHttpUrl()
    val origin = url
    var offset = if (validator.isNotEmpty()) partial.length() else 0L
    repeat(11) {
        require(url.isHttps && url.username.isEmpty() && url.password.isEmpty())
        val request = Request.Builder().url(url).header("Accept-Encoding", "identity").apply {
            if (offset > 0) header("Range", "bytes=$offset-").header("If-Range", validator)
            if (url == origin && !cookie.isNullOrBlank()) header("Cookie", cookie)
            if (!userAgent.isNullOrBlank()) header("User-Agent", userAgent)
        }.build()
        val call = client.newCall(request)
        stop = call::cancel
        try {
            val redirect = withContext(Dispatchers.IO) {
                call.execute().use { response ->
                    if (response.isRedirect) {
                        offset = 0
                        return@withContext response.header("Location")?.let(url::resolve)
                            ?: throw TransferFailure("Invalid redirect")
                    }
                    if (response.code in setOf(408, 429, 500, 502, 503, 504))
                        throw TransientFailure(response.retryAfter())
                    if (response.code == 416 && offset > 0) {
                        offset = 0
                        validator = ""
                        return@withContext url
                    }
                    if (response.code !in setOf(200, 206)) throw TransferFailure("HTTP ${response.code}")
                    val body = response.body ?: throw TransferFailure("Empty response")
                    val etag = response.header("ETag")?.takeIf { it.startsWith('"') && it.endsWith('"') }
                        ?: response.header("Last-Modified").orEmpty()
                    val total = if (response.code == 206) {
                        val range = Regex("bytes ([0-9]+)-([0-9]+)/([0-9]+)").matchEntire(response.header("Content-Range").orEmpty())
                            ?: throw TransferFailure("Invalid partial response")
                        val (start, end, size) = range.destructured
                        if (offset <= 0 || start.toLong() != offset || end.toLong() != size.toLong() - 1 ||
                            size.toLong() <= offset || etag != validator) {
                            validator = ""
                            throw TransferFailure("Download changed. Start again.")
                        }
                        size.toLong()
                    } else {
                        offset = 0
                        body.contentLength()
                    }
                    if (total > 0 && total - offset > partial.parentFile!!.usableSpace) throw TransferFailure("Not enough storage")
                    val output = try { partial.outputStreamForDownload(offset > 0) }
                    catch (_: IOException) { throw TransferFailure("Cannot open temporary download") }
                    output.use {
                        // Never replay a redirected resource's validators
                        // at the original URL or an unrelated redirect target.
                        validator = if (url == origin) etag else ""
                        withContext(Dispatchers.Main.immediate) { progress(offset, total, 0L) }
                        val stream = body.byteStream()
                        val buffer = ByteArray(64 * 1024)
                        var last = SystemClock.elapsedRealtime()
                        var lastBytes = offset
                        while (true) {
                            ensureActive()
                            val n = stream.read(buffer)
                            if (n < 0) break
                            if (total >= 0 && n > total - offset) throw TransferFailure("Response exceeded its expected length")
                            try { output.write(buffer, 0, n) }
                            catch (_: IOException) { throw TransferFailure("Cannot write temporary download") }
                            offset += n
                            val now = SystemClock.elapsedRealtime()
                            if (now - last >= 500) {
                                val speed = (offset - lastBytes) * 1000 / (now - last)
                                withContext(Dispatchers.Main.immediate) { progress(offset, total, speed) }
                                last = now
                                lastBytes = offset
                            }
                        }
                    }
                    if (total >= 0 && total != offset) throw TransientFailure()
                    withContext(Dispatchers.Main.immediate) { progress(offset, offset, 0L) }
                    null
                }
            }
            if (redirect == null) return
            url = redirect
        } finally {
            stop = null
        }
    }
    throw TransferFailure("Too many redirects")
}

private fun File.outputStreamForDownload(append: Boolean) = java.io.FileOutputStream(this, append)
