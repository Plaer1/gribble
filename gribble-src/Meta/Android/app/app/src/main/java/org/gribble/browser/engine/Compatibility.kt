package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.content.Context
import android.util.AtomicFile
import org.json.JSONObject
import java.net.URL
import javax.net.ssl.HttpsURLConnection

/** Only compatibility data crosses the network. The renderer ships in the APK. */
internal object Compatibility {
    private const val MIB = 1024 * 1024
    private val names = listOf("dark-sites.config","detector-hints.config","dynamic-theme-fixes.config",
        "inversion-fixes.config","static-themes.config","color-schemes.drconf")
    private val commit = Regex("[a-f0-9]{40}")

    // Match LibWebView/Application.cpp's version 1 compatibility cache.
    fun nativeRecord(data: JSONObject, installedAt: Long): ByteArray {
        require(installedAt > 0 && installedAt <= System.currentTimeMillis() + 86400000L)
        val revision = data.getString("revision")
        require(commit.matches(revision))
        val files = data.getJSONObject("files")
        require(files.length() == names.size)
        for (name in names) {
            val text = files.get(name)
            require(text is String && text.isNotEmpty() && '\u0000' !in text && text.toByteArray().size <= 2 * MIB)
        }
        val bytes = JSONObject().put("version",1).put("commit",revision)
            .put("updatedAt",installedAt).put("lastCheckedAt",installedAt)
            .put("files",files).toString().toByteArray()
        require(bytes.size <= 8 * MIB)
        return bytes
    }

    fun installedAt(context: Context) = cache(context).baseFile.lastModified()

    private fun cache(context: Context) = AtomicFile(context.filesDir.resolve("appearance-data.json"))
    fun clear(context: Context) = cache(context).delete()
    fun read(context: Context): JSONObject? = runCatching {
        JSONObject(cache(context).readFully().decodeToString())
    }.getOrNull()

    fun store(context: Context, data: JSONObject) {
        val file = cache(context)
        val output = file.startWrite()
        try {
            output.write(data.toString().toByteArray())
            file.finishWrite(output)
        } catch (error: Exception) {
            file.failWrite(output)
            throw error
        }
    }

    private fun fetch(url: String, limit: Int): ByteArray {
        val connection = URL(url).openConnection() as HttpsURLConnection
        try {
            connection.connectTimeout = 10000
            connection.readTimeout = 15000
            connection.instanceFollowRedirects = false
            connection.setRequestProperty("User-Agent","Gribble-Android")
            connection.setRequestProperty("Accept",if (connection.url.host == "api.github.com")
                "application/vnd.github+json" else "application/octet-stream")
            connection.setRequestProperty("Cache-Control","no-cache")
            connection.useCaches = false
            require(connection.responseCode == 200) { "GitHub returned HTTP ${connection.responseCode}" }
            val bytes = connection.inputStream.use { it.readNBytes(limit + 1) }
            require(bytes.size in 1..limit) { uiText("Empty or oversized compatibility response") }
            return bytes
        } finally {
            connection.disconnect()
        }
    }

    fun download(installed: String, progress: (Int) -> Unit,
                 read: (String,Int) -> ByteArray = ::fetch): JSONObject? {
        progress(0)
        val ref = read("https://api.github.com/repos/darkreader/darkreader/git/ref/heads/main",65536)
        val record = JSONObject(ref.decodeToString(throwOnInvalidSequence = true)).getJSONObject("object")
        val sha = record.getString("sha")
        require(record.getString("type") == "commit" && commit.matches(sha)) { uiText("Invalid GitHub revision") }
        if (sha == installed) return null
        val files = JSONObject()
        var left = 8 * MIB
        for ((index,name) in names.withIndex()) {
            progress(index + 1)
            val bytes = read("https://raw.githubusercontent.com/darkreader/darkreader/$sha/src/config/$name",minOf(left,2*MIB))
            left -= bytes.size
            files.put(name,bytes.decodeToString(throwOnInvalidSequence = true))
        }
        return JSONObject().put("revision",sha).put("files",files)
    }
}
