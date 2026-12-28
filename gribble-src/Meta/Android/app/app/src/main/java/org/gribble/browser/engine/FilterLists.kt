package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.content.Context
import android.net.Uri
import android.util.AtomicFile
import java.io.File
import java.io.InputStream
import java.net.URL
import java.util.UUID
import javax.net.ssl.HttpsURLConnection
import org.gribble.browser.data.UserSettings
import org.json.JSONArray
import org.json.JSONObject

data class FilterSource(val title: String, val group: String, val owners: List<String>, val urls: List<String>) {
    fun json() = JSONObject().put("title",title).put("group",group).put("owners",JSONArray(owners)).put("urls",JSONArray(urls))
    companion object {
        fun parse(obj: JSONObject): FilterSource {
            fun values(key: String) = obj.getJSONArray(key).let { a -> List(a.length()) { a.getString(it) } }
            return FilterSource(obj.getString("title"),obj.getString("group"),values("owners"),values("urls"))
        }
    }
}

data class Subscription(val source: FilterSource, val id: String, val size: Int, val updated: Long, val enabled: Boolean) {
    fun json() = source.json().put("id",id).put("size",size).put("updated",updated).put("enabled",enabled)
    fun file(dir: File) = AtomicFile(dir.resolve(UUID.fromString(id).toString()+".txt"))
}

object FilterLists {
    private const val MIB = 1024 * 1024
    fun catalog(context: Context, recommendedOnly: Boolean = false): List<FilterSource> {
        val array = JSONArray(SceneAssets.read(context,"subscriptions.json"))
        return (0 until array.length()).mapNotNull {
            val row = array.getJSONObject(it)
            if (!recommendedOnly || row.optBoolean("recommended")) FilterSource.parse(row) else null
        }
    }

    fun saved(text: String): List<Subscription> {
        val array = JSONArray(text)
        return List(array.length()) {
            val row = array.getJSONObject(it)
            Subscription(FilterSource.parse(row),row.getString("id"),row.getInt("size"),row.getLong("updated"),row.getBoolean("enabled"))
        }
    }

    fun persist(settings: UserSettings, rows: List<Subscription>) {
        settings.subscriptions = JSONArray(rows.map { it.json() }).toString()
    }

    fun read(input: InputStream): ByteArray {
        val bytes = input.readNBytes(8*MIB+1)
        require(bytes.size <= 8*MIB) { uiText("Choose a filter list under 8 MB.") }
        val text = bytes.decodeToString(throwOnInvalidSequence=true).removePrefix("\uFEFF").trim()
        require(!text.startsWith("<") && !text.startsWith("{") && '\u0000' !in text &&
            text.lineSequence().any { it.isNotBlank() && !it.startsWith("!") && !it.startsWith("[") }) {
            uiText("Expected a plain text filter list.")
        }
        return text.toByteArray()
    }

    fun download(source: FilterSource): ByteArray {
        var failure: Exception? = null
        for (url in source.urls) {
            try {
                val uri = Uri.parse(url)
                require(uri.scheme=="https" && !uri.host.isNullOrBlank() && uri.userInfo==null)
                val connection = URL(url).openConnection() as HttpsURLConnection
                try {
                    connection.connectTimeout=10000
                    connection.readTimeout=15000
                    connection.instanceFollowRedirects=false
                    connection.useCaches=false
                    connection.setRequestProperty("User-Agent","Gribble-Android")
                    require(connection.responseCode==200) { "HTTP ${connection.responseCode}" }
                    return connection.inputStream.use(::read)
                } finally { connection.disconnect() }
            } catch (error: Exception) { failure=error }
        }
        throw failure ?: IllegalArgumentException(uiText("Choose a remote list."))
    }

    fun install(dir: File, rows: List<Subscription>, source: FilterSource, bytes: ByteArray): Subscription {
        val existing = rows.firstOrNull { it.source == source }
        require(existing != null || rows.size < 128) { uiText("Remove a list before adding another.") }
        require(bytes.size + rows.sumOf { it.size } - (existing?.size ?: 0) <= 24*MIB) { uiText("Lists exceed 24 MB in total.") }
        val next = Subscription(source,existing?.id ?: UUID.randomUUID().toString(),bytes.size,
            System.currentTimeMillis(),existing?.enabled ?: true)
        dir.mkdirs()
        val file = next.file(dir)
        val stream = file.startWrite()
        try {
            stream.write(bytes)
            file.finishWrite(stream)
        } catch (error: Exception) {
            file.failWrite(stream)
            throw error
        }
        return next
    }
}
