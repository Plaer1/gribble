package org.gribble.browser.data

import org.gribble.browser.uiText
import org.gribble.browser.engine.MEDIA
import org.gribble.browser.engine.Sensor
import org.gribble.browser.engine.mediaPolicies
import org.gribble.browser.engine.siteOrigin
import org.json.JSONArray
import org.json.JSONObject

private val sensors = linkedMapOf("camera" to Sensor.Camera, "geolocation" to Sensor.Location, "microphone" to Sensor.Microphone)

internal fun UserSettings.writeSitePolicies(settings: JSONObject) {
    for ((key, sensor) in sensors)
        settings.put(key, JSONObject().put("policy", if (sensor.blocked(this)) "block" else "ask"))
}

internal fun UserSettings.nativeAutoplay(): JSONObject {
    val filters = JSONArray()
    val sites = JSONObject(siteDecisions)
    for (origin in sites.keys()) {
        val row = sites.getJSONObject(origin)
        if (row.has(MEDIA))
            filters.put(JSONObject().put("filter", origin).put("policy", row.getString(MEDIA)))
    }
    return JSONObject().put("policy", autoplayPolicy).put("siteFilters", filters)
}

// LibWebView's PermissionManager persists durable decisions separately from Settings.
internal fun UserSettings.desktopPermissions(): JSONObject {
    val decisions = JSONArray()
    val sites = JSONObject(siteDecisions)
    for (origin in sites.keys()) {
        val row = sites.getJSONObject(origin)
        for ((key, sensor) in sensors) if (row.has(sensor.name))
            decisions.put(JSONObject().put("origin", origin).put("permission", key).put("decision", row.getString(sensor.name)))
    }
    return JSONObject().put("version", 1).put("decisions", decisions).put("embargoes", JSONArray())
}

internal fun prepareSiteChanges(settings: JSONObject, permissions: JSONObject): UserSettings.() -> Unit {
    require(permissions.getInt("version") == 1)
    val blocked = sensors.mapNotNull { (key, sensor) ->
        when (settings.getJSONObject(key).getString("policy")) {
            "ask" -> null
            "block" -> sensor.name
            else -> error(uiText("Invalid permission policy"))
        }
    }.joinToString(",")
    val sites = JSONObject()
    fun add(origin: String, name: String, choice: String) {
        require(siteOrigin(origin) == origin)
        val row = sites.optJSONObject(origin) ?: JSONObject()
        require(!row.has(name))
        sites.put(origin, row.put(name, choice))
    }
    val rows = permissions.getJSONArray("decisions")
    repeat(rows.length()) {
        val row = rows.getJSONObject(it)
        val sensor = sensors.getValue(row.getString("permission"))
        val choice = row.getString("decision")
        require(choice == "allow" || choice == "block")
        add(row.getString("origin"), sensor.name, choice)
    }
    val media = settings.getJSONObject("autoplay")
    val default = media.getString("policy")
    require(default in mediaPolicies)
    val filters = media.getJSONArray("siteFilters")
    repeat(filters.length()) {
        val row = filters.getJSONObject(it)
        val policy = row.getString("policy")
        require(policy in mediaPolicies)
        add(row.getString("filter"), MEDIA, policy)
    }
    val serialized = sites.toString()
    return {
        blockedSensors = blocked
        autoplayPolicy = default
        siteDecisions = serialized
    }
}
