package org.gribble.browser.data

import org.gribble.browser.uiText
import android.net.Uri
import org.json.JSONArray
import org.json.JSONObject
import java.net.URLEncoder

data class Provider(val key: String, val name: String, val nickname: String, val url: String, val form: String = "",
                    val suggest: String = "",val format: String = "opensearch", val enabled: Boolean = true, val image: ImageSearch? = null) {
    fun request(query: String): SearchRequest.Remote {
        fun encode(text: String) = URLEncoder.encode(text,"UTF-8")
        val body = when {
            form.isBlank() -> null
            "{{searchTerms}}" in form -> form.lines().filter(String::isNotBlank).joinToString("&") {
                val value = it.substringAfter('=').replace("{{searchTerms}}",query)
                encode(it.substringBefore('=').trim()) + "=" + encode(value)
            }
            else -> form.replace("%s",encode(query))
        }
        return SearchRequest.Remote(url.replace("%s",Uri.encode(query)).replace("%S",query),body)
    }

    fun validate() {
        require(name.isNotBlank() && name.length <= 96) { uiText("Use a name of up to 96 characters.") }
        checkNickname(nickname)
        image?.validate()
        if (suggest.isNotBlank()) {
            require(suggest.startsWith("https://") && "%s" in suggest &&
                org.gribble.browser.engine.httpsOrigin(suggest.replace("%s","query")) != null &&
                '%' !in Uri.parse(suggest).encodedAuthority.orEmpty() && '#' !in suggest) {
                uiText("Use an HTTPS suggestion URL with a fixed host and %s in the query.")
            }
            require(format in setOf("opensearch","phrases"))
        }
        val uri = Uri.parse(url)
        require(url.startsWith("https://") && org.gribble.browser.engine.httpsOrigin(url.replace("%s","term").replace("%S","term")) != null && uri.userInfo == null &&
            !uri.encodedAuthority.orEmpty().contains("%") && '\\' !in url && url.none(Char::isWhitespace)) {
            uiText("Enter an HTTPS address with a fixed host.")
        }
        val placeholder = "%s" in url || "%S" in url
        if (form.isBlank()) require(placeholder) { uiText("Include %s or %S in the search URL.") }
        else {
            val valid = if ("{{searchTerms}}" in form) {
                val rows = form.lines().filter(String::isNotBlank)
                rows.all { '=' in it && it.substringBefore('=').isNotBlank() } &&
                    rows.any { "{{searchTerms}}" in it.substringAfter('=') }
            } else "%s" in form && form.all { it.code in 33..126 } && form.split('&').all { it.indexOf('=') > 0 }
            require(!placeholder && valid) { uiText("Use a fixed URL and one field per line, such as q={{searchTerms}}.") }
        }
    }

    fun json() = JSONObject().put("key",key).put("name",name).put("nickname",nickname).put("url",url).put("form",form)
        .put("suggest",suggest).put("format",format).put("enabled",enabled).put("image",image?.json())
}

fun checkNickname(value: String) {
    require(Regex("[a-z0-9._-]{1,32}").matches(value)) { uiText("Use 1–32 letters, numbers, dots, hyphens or underscores.") }
}

sealed interface SearchRequest {
    data class Local(val scope: String,val query: String): SearchRequest
    data class Remote(val address: String,val form: String?): SearchRequest
    data class Error(val message: String): SearchRequest
}

private fun UserSettings.savedProviders(): List<Provider> {
    if (searchCatalog.isEmpty()) return if (customSearch.isBlank()) emptyList()
        else listOf(Provider(customSearch,"Custom","custom",customSearch))
    val entries = JSONArray(searchCatalog)
    return List(entries.length()) { i ->
        val row = entries.getJSONObject(i)
        Provider(row.getString("key"),row.getString("name"),row.getString("nickname"),row.getString("url"),row.optString("form"),
            row.optString("suggest"),row.optString("format","opensearch"),row.optBoolean("enabled",true),
            row.optJSONObject("image")?.let { ImageSearch(it.getString("url"),it.optString("form")) })
    }
}

fun UserSettings.catalogProviders(): List<Provider> {
    val saved = savedProviders().associateBy { it.key }.toMutableMap()
    return builtins.map { saved.remove(it.key) ?: it } + saved.values
}

fun UserSettings.allProviders() = catalogProviders().filter { it.enabled }

private fun List<Provider>.resolve(key: String) = firstOrNull { it.key == key || it.key == key+"%s" }

fun UserSettings.provider(key: String): Provider {
    val active = allProviders()
    return active.resolve(key) ?: active.resolve(providers.getValue("DuckDuckGo")) ?: active.first()
}

internal fun UserSettings.validateCatalog(rows: List<Provider>, aliases: Collection<String> = localNames.values) {
    val active = rows.filter { it.enabled }
    require(active.isNotEmpty()) { uiText("Keep at least one engine enabled.") }
    require(rows.distinctBy { it.key }.size == rows.size && rows.distinctBy { it.nickname }.size == rows.size &&
        rows.distinctBy { it.name.lowercase() }.size == rows.size && rows.none { it.nickname in aliases }) {
        uiText("Choose a unique name and nickname, including hidden engines.")
    }
}

fun UserSettings.saveCatalog(rows: List<Provider>) {
    validateCatalog(rows)
    val active = rows.filter { it.enabled }
    if (active.none { it.key==imageEngine && it.image!=null }) imageEngine=""
    // Keep unchanged built-ins on the desktop definitions when Gribble updates.
    searchCatalog = JSONArray(rows.filterNot { it in builtins }.map { it.json() }).toString()
    if (searchEngine.isNotEmpty() && active.resolve(searchEngine)==null) searchEngine=provider(searchEngine).key
    if (active.resolve(privateSearch)==null) privateSearch=""
    if (active.resolve(lastEngine)==null) lastEngine=""
}

internal fun UserSettings.selectedSearchProvider(privateTab: Boolean): Provider? {
    if (searchEngine.isEmpty() && !(privateTab && privateSearch.isNotBlank())) return null
    return searchProvider(privateTab)
}

fun UserSettings.searchProvider(privateTab: Boolean): Provider {
    if (privateTab) return provider(privateSearch.ifBlank { searchEngine })
    if (keepEngine && lastEngine.isNotBlank()) allProviders().find { it.key==lastEngine }?.let { return it }
    return provider(searchEngine)
}

fun UserSettings.engineRequest(input: String, privateTab: Boolean, dashboard: Boolean,
                               override: Provider? = null): SearchRequest {
    val text = input.trim()
    val alias = text.takeWhile { !it.isWhitespace() }
    if (alias.startsWith('@')) {
        val name = alias.drop(1).lowercase()
        val query = text.drop(alias.length).trimStart()
        val scope = localNames.entries.firstOrNull { it.value == name }?.key
        if (privateTab && scope=="history") return SearchRequest.Error(uiText("History search is unavailable in no-history tabs."))
        if (scope != null) return if (scope in enabledScopes) SearchRequest.Local(scope,query)
            else SearchRequest.Error(uiText("The @%1 shortcut is turned off.", name))
        val selected = allProviders().firstOrNull { it.nickname == name }
            ?: return SearchRequest.Error(uiText("Unknown search shortcut. Check Settings → Search."))
        return if (query.isBlank()) SearchRequest.Error(uiText("Type a query after @%1.", name)) else selected.request(query)
    }
    if (!dashboard && !addressSearch) return SearchRequest.Error(uiText("Address search is off. Enter a website address."))
    val selected = override ?: selectedSearchProvider(privateTab)
        ?: return SearchRequest.Error(uiText("Choose an engine or type a search nickname."))
    return selected.request(text)
}
