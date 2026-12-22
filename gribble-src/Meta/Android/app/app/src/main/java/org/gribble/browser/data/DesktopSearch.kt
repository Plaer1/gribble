package org.gribble.browser.data

import org.json.JSONArray
import org.json.JSONObject

private val searchFlags = mapOf(
    "addressSearchEnabled" to UserSettings::addressSearch,
    "addressSuggestionsEnabled" to UserSettings::addressSuggestions,
    "directSiteSuggestionsEnabled" to UserSettings::directSites,
    "searchFieldEnabled" to UserSettings::toolbarSearch,
    "searchFieldIsButton" to UserSettings::searchAsButton,
    "searchFieldSuggestionsEnabled" to UserSettings::fieldSuggestions,
    "suggestionsRequireNickname" to UserSettings::requireNickname,
    "showEngineNickname" to UserSettings::showNickname,
    "searchSelectionInBackground" to UserSettings::searchSelectionInBackground,
    "alwaysSearchInNewTab" to UserSettings::newTabSearch,
    "showEngineIcon" to UserSettings::showEngineIcon,
    "searchFieldOnDashboard" to UserSettings::searchDashboard,
    "keepLastSelectedEngine" to UserSettings::keepEngine,
    "retainTypedSearchText" to UserSettings::retainQuery,
    "bookmarksShortcutEnabled" to UserSettings::bookmarkShortcut,
    "historyShortcutEnabled" to UserSettings::historyShortcut,
    "tabsShortcutEnabled" to UserSettings::tabsShortcut
)

private val shortcuts = mapOf(
    "bookmarksShortcutNickname" to UserSettings::bookmarkAlias,
    "historyShortcutNickname" to UserSettings::historyAlias,
    "tabsShortcutNickname" to UserSettings::tabsAlias
)

internal fun UserSettings.desktopSearch(): JSONObject {
    val data = JSONObject()
    for ((key, pref) in searchFlags) data.put(key,pref.get(this))
    for ((key, pref) in shortcuts) data.put(key,pref.get(this))
    val catalog = catalogProviders()
    val custom = JSONArray()
    val overrides = JSONArray()
    for ((index, provider) in catalog.withIndex()) {
        val id = builtinIds[provider.key]
        if (id == null) custom.put(provider.desktopRecord(provider.key,custom.length()))
        else if (provider !in builtins) overrides.put(provider.desktopRecord(id,index))
    }
    fun selected(key: String): Any {
        val row = catalog.firstOrNull { it.enabled && (it.key == key || it.key == key + "%s") }
            ?: return JSONObject.NULL
        return builtinIds[row.key] ?: row.key
    }
    return data.put("custom",custom).put("builtinOverrides",overrides)
        .put("defaultEngineId",selected(searchEngine)).put("privateEngineId",selected(privateSearch))
        .put("lastSelectedEngineId",selected(lastEngine)).put("imageEngineId",selected(imageEngine))
}

private fun JSONObject.records(name: String): List<JSONObject> {
    if (!has(name)) return emptyList()
    val records = getJSONArray(name)
    return List(records.length()) { records.getJSONObject(it) }.sortedBy { it.getInt("order") }
}

internal fun UserSettings.prepareSearchChanges(data: JSONObject): UserSettings.() -> Unit {
    val flags = searchFlags.map { (key, pref) -> pref to data.getBoolean(key) }
    val aliases = shortcuts.map { (key, pref) -> pref to data.getString(key).also(::checkNickname) }
    require(aliases.distinctBy { it.second }.size == aliases.size)
    val keys = builtinIds.entries.associate { it.value to it.key }
    val overrides = data.records("builtinOverrides")
    val byId = overrides.associateBy { it.getString("id") }
    require(byId.size == overrides.size && keys.keys.containsAll(byId.keys))
    val removed = data.optJSONArray("removedBuiltinEngineIds") ?: JSONArray()
    val hidden = List(removed.length()) { removed.getString(it) }.toSet()
    val rows = builtins.map { original ->
        val id = builtinIds.getValue(original.key)
        val provider = byId[id]?.androidProvider(original.key) ?: original
        if (id in hidden) provider.copy(enabled=false) else provider
    } + data.records("custom").map {
        val id = it.getString("id")
        require(id.isNotBlank() && !id.startsWith("builtin:") && id !in builtinIds)
        it.androidProvider(id)
    }
    validateCatalog(rows,aliases.map { it.second })
    fun selection(field: String): String {
        require(data.has(field))
        if (data.isNull(field)) return ""
        val id = data.getString(field)
        val key = keys[id] ?: id
        val provider = rows.single { it.key == key && it.enabled }
        if (field == "imageEngineId") require(provider.image != null)
        return key
    }
    val default = selection("defaultEngineId")
    val privateKey = selection("privateEngineId")
    val last = selection("lastSelectedEngineId")
    val image = selection("imageEngineId")
    return {
        val changed = default != searchEngine
        flags.forEach { (pref, value) -> pref.set(this,value) }
        aliases.forEach { (pref, value) -> pref.set(this,value) }
        saveCatalog(rows)
        searchEngine = default
        privateSearch = privateKey
        lastEngine = if (changed || !keepEngine || default.isEmpty()) "" else last
        imageEngine = image
    }
}

// Match WebUI/SettingsUI.cpp loadEngines and settings/search.js exportCustomSearchEngines.
internal fun UserSettings.customSearchBackup(): ByteArray {
    val engines = JSONArray()
    for (provider in catalogProviders()) {
        if (provider.key in builtinIds) continue
        val row = provider.desktopRecord(provider.key,engines.length())
            .put("builtin",false)
            .put("supportsSuggestions",provider.suggest.isNotBlank())
            .put("supportsImageSearch",provider.image != null)
        if (!row.has("parameters")) row.put("parameters",JSONArray())
        row.optJSONObject("imageSearch")?.let { if (!it.has("parameters")) it.put("parameters",JSONArray()) }
        engines.put(row)
    }
    return JSONObject().put("version",1).put("engines",engines).toString(2).toByteArray()
}
