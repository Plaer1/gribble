package org.gribble.browser.data

import org.gribble.browser.uiText
import java.net.URL
import java.net.URLEncoder
import javax.net.ssl.HttpsURLConnection
import kotlinx.coroutines.*
import org.gribble.browser.model.BrowserModel
import org.json.JSONArray

internal data class Suggestion(val title: String, val detail: String, val tab: Int? = null, val url: String? = null)
internal data class Completion(val engine: Provider,val query: String) {
    val address get() = engine.suggest.replace("%s",URLEncoder.encode(query,"UTF-8").replace("+","%20"))
}

internal fun UserSettings.completion(input: String,privateTab: Boolean,address: Boolean,choice: Provider?=null): Completion? {
    if (privateTab || (if (address) !addressSearch || !addressSuggestions else !fieldSuggestions)) return null
    val value = input.trim()
    val tagged = value.startsWith('@')
    if (requireNickname && !tagged) return null
    val prefix = value.takeWhile { !it.isWhitespace() }
    val engine = if (tagged) {
        val alias = prefix.drop(1).lowercase()
        if (alias in localNames.values) return null
        allProviders().firstOrNull { it.nickname == alias } ?: return null
    } else choice ?: selectedSearchProvider(false) ?: return null
    val query = if (tagged) value.drop(prefix.length).trimStart() else value
    if (engine.suggest.isEmpty() || query.length !in 2..256 || '@' in query ||
        query.any { it.isISOControl() } || BrowserModel.addressFrom(query)!=null ||
        Regex("(^|\\s)([a-zA-Z][a-zA-Z0-9+.-]*:|[/\\\\]|[^\\s]+\\.[a-zA-Z]{2,}\\b)").containsMatchIn(query)) return null
    return Completion(engine,query)
}

internal fun BrowserModel.localMatches(input: String,address: Boolean): List<Suggestion> {
    val text=input.trimStart()
    if (text.isBlank()) return emptyList()
    val alias=text.takeWhile { !it.isWhitespace() }
    val named=alias.startsWith('@')
    val query=if (named) text.drop(alias.length).trim() else text.trim()
    val privateTab=activeTab?.isPrivate ?: privateSession
    val scope=if (named) {
        if (alias.length==text.length) return emptyList()
        settings.localNames.entries.firstOrNull { it.value==alias.drop(1).lowercase() && it.key in settings.enabledScopes }?.key
            ?: return emptyList()
    } else if (address && settings.directSites) "bookmarks" else return emptyList()
    fun matches(name: String,url: String) = name.contains(query,true) || url.contains(query,true)
    val rows=when(scope) {
        "tabs" -> tabControls.strip.asSequence().filter { it.id!=activeTabId && it.isPrivate==privateTab && matches(it.title,it.url) }
            .map { Suggestion(it.title.ifBlank { it.url.ifBlank { uiText("New tab") } },if (it.url.isBlank()) uiText("Open tab") else uiText("Open tab · %1", it.url),tab=it.id) }
        "history" -> if (privateTab) emptySequence() else library.history.asSequence().filter { matches(it.title,it.url) }
            .map { Suggestion(it.title,uiText("History · %1", it.url),url=it.url) }
        else -> library.bookmarks.asSequence().filter { matches(it.title,it.url) }
            .map { Suggestion(it.title.ifBlank { it.url },uiText("Bookmark · %1", it.url),url=it.url) }
    }
    return rows.distinctBy { it.tab ?: it.url }.take(5).toList()
}

internal object Suggestions {
    const val limit=65536
    fun parse(bytes: ByteArray,format: String): List<String> {
        if (bytes.size>limit) return emptyList()
        val data=runCatching { JSONArray(bytes.toString(Charsets.UTF_8)) }.getOrNull() ?: return emptyList()
        val phrases=format=="phrases"
        val items=if (phrases) data else data.optJSONArray(1) ?: return emptyList()
        return (0 until minOf(40,items.length())).asSequence().mapNotNull {
            (if (phrases) items.optJSONObject(it)?.opt("phrase") else items.opt(it)) as? String
        }.map { it.trim() }.filter { it.length in 1..256 && it.none(Char::isISOControl) }
            .distinctBy { it.lowercase() }.take(5).toList()
    }

    suspend fun fetch(request: Completion): List<String> = withContext(Dispatchers.IO) {
        ensureActive()
        val conn=try { URL(request.address).openConnection() as HttpsURLConnection }
            catch (_: java.io.IOException) { return@withContext emptyList() }
        try {
            conn.instanceFollowRedirects=false
            conn.useCaches=false
            conn.connectTimeout=2000
            conn.readTimeout=2000
            conn.setRequestProperty("Accept","application/json, application/x-suggestions+json")
            if (conn.responseCode!=200 || conn.contentLengthLong>limit) return@withContext emptyList()
            val bytes=conn.inputStream.use { it.readNBytes(limit+1) }
            ensureActive()
            parse(bytes,request.engine.format)
        } catch (_: java.io.IOException) {
            emptyList()
        } finally { conn.disconnect() }
    }
}
