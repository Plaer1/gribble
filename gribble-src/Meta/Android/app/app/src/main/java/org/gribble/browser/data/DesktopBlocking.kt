package org.gribble.browser.data

import org.gribble.browser.uiText
import org.gribble.browser.engine.DynamicRules
import org.gribble.browser.engine.FilterLists
import org.json.JSONArray
import org.json.JSONObject

// Bit order is part of LibFetch's rust_content_blocker_create_with_resource_pack_debug_and_tags ABI.
private val embedTags = listOf("fb-embeds", "twitter-embeds", "linked-in-embeds")
private const val STARTER = "android-starter"

internal fun UserSettings.desktopBlocking(): JSONObject {
    val lists = JSONArray()
    fun add(id: String, title: String, enabled: Boolean) {
        lists.put(JSONObject().put("identifier", id).put("name", title).put("enabled", enabled))
    }
    add(STARTER, "Gribble starter filters", starterFilters)
    FilterLists.saved(subscriptions).forEach { add("android-${it.id}", it.source.title, it.enabled) }
    return JSONObject().put("enabled", blockContent).put("enableMyFilters", useMyFilters)
        .put("useCosmeticFilters", cosmeticFilters).put("ignoreGenericCosmeticFilters", ignoreGeneric)
        .put("blockRemoteFonts", blockFonts).put("blockScripting", blockScripts)
        .put("blockCspReports", blockCspReports).put("disablePrefetching", disablePrefetching)
        .put("customFilters", filterRules).put("dynamicRules", dynamicRules)
        .put("disabledSites", JSONArray(exemptSites().toList()))
        .put("socialEmbedTags", JSONArray(embedTags.filterIndexed { i, _ -> embedMask and (1 shl i) != 0 }))
        .put("localLists", lists)
}

internal fun UserSettings.prepareBlockingChanges(settings: JSONObject): UserSettings.() -> Unit {
    val enabled = settings.getBoolean("enabled")
    val mine = settings.getBoolean("enableMyFilters")
    val cosmetics = settings.getBoolean("useCosmeticFilters")
    val generic = settings.getBoolean("ignoreGenericCosmeticFilters")
    val fonts = settings.getBoolean("blockRemoteFonts")
    val scripts = settings.getBoolean("blockScripting")
    val reports = settings.getBoolean("blockCspReports")
    val prefetch = settings.getBoolean("disablePrefetching")
    val custom = settings.getString("customFilters")
    require(custom.length <= 65536)
    val rules = settings.getString("dynamicRules")
    if (rules != dynamicRules) DynamicRules(rules) { publicSuffixes }
    val sites = settings.getJSONArray("disabledSites")
    val hosts = List(sites.length()) {
        requireNotNull(blockingHost(sites.getString(it))) { uiText("Invalid site exception") }
    }.distinct().joinToString("\n")
    val tags = settings.getJSONArray("socialEmbedTags")
    val mask = (0 until tags.length()).fold(0) { bits, i ->
        val index = embedTags.indexOf(tags.getString(i))
        require(index >= 0)
        bits or (1 shl index)
    }
    val lists = settings.getJSONArray("localLists")
    val flags = buildMap {
        repeat(lists.length()) {
            val row = lists.getJSONObject(it)
            require(put(row.getString("identifier"), row.getBoolean("enabled")) == null)
        }
    }
    val starter = flags.getValue(STARTER)
    return {
        // Merge into the latest metadata so a download during editing survives.
        val current = FilterLists.saved(subscriptions)
        val updated = current.map { row ->
            flags["android-${row.id}"]?.let { row.copy(enabled = it) } ?: row
        }
        if (updated != current) FilterLists.persist(this, updated)
        starterFilters = starter
        embedMask = mask
        blockContent = enabled
        useMyFilters = mine
        cosmeticFilters = cosmetics
        ignoreGeneric = generic
        blockFonts = fonts
        blockScripts = scripts
        blockCspReports = reports
        disablePrefetching = prefetch
        filterRules = custom
        dynamicRules = rules
        blockerExceptions = hosts
    }
}
