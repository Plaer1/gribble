package org.gribble.browser.data

import org.gribble.browser.uiText
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.ChromePage
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

internal val dashboardPages = mapOf("about:settings" to ChromePage.Settings, "about:history" to ChromePage.History,
    "about:bookmarks" to ChromePage.Bookmarks, "about:help" to ChromePage.Help)

internal fun favoriteAddress(raw: String): String? =
    dashboardPages.keys.find { it == raw.trim() } ?: dashboardAddress(raw)

internal data class FavoriteLink(val id: String, val title: String, val url: String) {
    fun json()=JSONObject().put("id",id).put("title",title).put("url",url)
    fun valid()=title.isNotBlank() && title.toByteArray().size<=256 && url.toByteArray().size<=4096 &&
        favoriteAddress(url)!=null
}

internal fun JSONArray.links()=List(length()) { i ->
    val row=getJSONObject(i)
    FavoriteLink(row.getString("id"),row.getString("title"),row.getString("url"))
}

internal fun UserSettings.customLinks(): List<FavoriteLink> {
    if (favoriteEntries.isNotBlank()) return JSONArray(favoriteEntries).links()
    return customFavorites.lines().filter { it.isNotBlank() }.mapIndexed { i,line ->
        val address=line.substringAfterLast('|').trim()
        val url=favoriteAddress(address) ?: address
        val title=line.substringBeforeLast('|',"").trim().ifBlank { android.net.Uri.parse(url).host ?: url }
        FavoriteLink(UUID.nameUUIDFromBytes("$i:$line".toByteArray()).toString(),title,url)
    }
}

internal fun UserSettings.saveLinks(links: List<FavoriteLink>) {
    favoriteEntries=JSONArray(links.map { it.json() }).toString()
    customFavorites=""
}

internal fun UserSettings.exportDashboard(): ByteArray {
    val links=customLinks()
    require(links.all { it.valid() }) { uiText("Fix invalid custom favorites before exporting.") }
    val weather=JSONObject(weatherOptions)
    val scene=JSONObject(background)
    val rows=widgets.map { w ->
        JSONObject().put("kind",w.name.lowercase()).put("enabled",w.toggle.get(this)).put("width",if (w.full(this)) 2 else 1)
    }.toMutableList()
    rows.add(favoritesPosition.toIntOrNull()?.coerceIn(0,rows.size) ?: 0,
        JSONObject().put("kind","favorites").put("enabled",showBookmarksOnNewTab).put("width",if (wideFavorites) 2 else 1))
    val bytes=JSONObject().put("version",3).put("notes",notes)
        .put("favoritesSource",if (favoriteSource=="custom") "favorites" else "bookmarks")
        .put("favoritesFolderId",if (favoriteSource=="folder") favoriteFolder.ifBlank { JSONObject.NULL } else JSONObject.NULL)
        .put("favorites",JSONArray(links.map { it.json() })).put("widgets",JSONArray(rows))
        .put("weather",JSONObject().put("temperatureUnit",weather.optString("temperatureUnit","celsius"))
            .put("location",weather.optJSONObject("location") ?: JSONObject.NULL))
        .put("effects",JSONObject().put("enabled",scene.getBoolean("enabled")).put("pattern",scene.getString("pattern"))
            .put("color",scene.optString("color")).put("intensity",scene.getDouble("intensity")).put("size",scene.getDouble("size")))
        .toString().toByteArray()
    require(bytes.size<=65536) { uiText("The dashboard exceeds Gribble’s 64 KiB limit. Shorten notes or remove favorites.") }
    require(AppearancePolicy.validDashboard(bytes)) { uiText("These settings exceed Gribble’s desktop limits. Check favorites, folder and weather.") }
    return bytes
}

internal class DashboardImport(bytes: ByteArray) {
    init {
        require(bytes.size<=65536 && AppearancePolicy.validDashboard(bytes)) { uiText("Choose a valid Gribble version 3 dashboard up to 64 KiB.") }
    }
    private val doc=JSONObject(bytes.decodeToString())
    private val rows=doc.getJSONArray("widgets")
    private val order=List(rows.length()) { rows.getJSONObject(it) }
    private val effects=doc.getJSONObject("effects")
    private val weather=doc.getJSONObject("weather")
    val city=weather.optJSONObject("location")?.getString("name")
    val links=doc.getJSONArray("favorites").links()
    val folder=if (doc.isNull("favoritesFolderId")) "" else doc.getString("favoritesFolderId")
    val pattern=effects.getString("pattern")
    val hasNotes=doc.getString("notes").isNotEmpty()
    val upgrades=links.count { it.url.startsWith("http:",true) }
    init {
        require(pattern!="clanker-sweep") { uiText("Choose LCARS on desktop before importing this older sweep pattern.") }
        require(links.all { it.valid() }) { uiText("Unsupported favorite. Use website addresses or about:settings, about:history, about:bookmarks or about:help.") }
    }

    fun applyTo(prefs: UserSettings, includeWeather: Boolean) {
        val scene=JSONObject(prefs.background)
        for (key in effects.keys()) scene.put(key,effects.get(key))
        val byName=Widget.entries.associateBy { it.name.lowercase() }
        val cards=order.mapNotNull { row -> byName[row.getString("kind")]?.let { it to row } }
        val position=order.indexOfFirst { it.getString("kind")=="favorites" }
        prefs.favoritesPosition=position.toString()
        prefs.wideFavorites=order[position].getInt("width")==2
        prefs.showBookmarksOnNewTab=order[position].getBoolean("enabled")
        prefs.widgetOrder=cards.joinToString(",") { it.first.name }
        prefs.wideWidgets=cards.filter { it.second.getInt("width")==2 }.joinToString(",") { it.first.name }
        for ((card,row) in cards) card.toggle.set(prefs,row.getBoolean("enabled"))
        prefs.notes=doc.getString("notes")
        prefs.saveLinks(links.map { it.copy(url=requireNotNull(favoriteAddress(it.url))) })
        prefs.favoriteFolder=folder
        prefs.favoriteSource=when {
            doc.getString("favoritesSource")=="favorites" -> "custom"
            folder.isNotEmpty() -> "folder"
            else -> "all"
        }
        prefs.weatherOptions=JSONObject(weather.toString()).apply {
            if (!includeWeather) put("location",JSONObject.NULL)
        }.toString()
        prefs.background=scene.toString()
    }
}
