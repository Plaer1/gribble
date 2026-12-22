package org.gribble.browser

import org.gribble.browser.data.*
import org.gribble.browser.engine.*
import org.json.JSONObject

internal fun desktopPermissionChecks(settings: UserSettings) = with(settings) {
    val origin = "https://permission.invalid:8443"
    siteDecisions = "{}"
    blockedSensors = ""
    autoplayPolicy = QUIET
    saveSite(origin, mapOf("Camera" to "allow", "Microphone" to "block", MEDIA to STOP))
    saveSite("https://sensor-only.invalid", mapOf("Camera" to "allow"))
    val preview = nativeWebsiteSettings()
    check(!preview.toString().contains("sensor-only.invalid") && !preview.has("camera"))
    val media = preview.getJSONObject("autoplay")
    check(media.getString("policy") == QUIET)
    val rule = media.getJSONArray("siteFilters").getJSONObject(0)
    check(rule.getString("filter") == origin && rule.getString("policy") == STOP)
    saveSite("https://sensor-only.invalid", mapOf("Camera" to "ask"))
    val main = desktopDraft()
    val permissions = desktopPermissions()
    val entries = permissions.getJSONArray("decisions")
    check(entries.length() == 2 && main.getJSONObject("autoplay").getJSONArray("siteFilters").length() == 1)
    main.getJSONObject("geolocation").put("policy", "block")
    main.getJSONObject("autoplay").put("policy", PLAY)
    siteDecisions = "{}"
    prepareSiteChanges(main, permissions)(this)
    fun camera(privateTab: Boolean) = policy(origin, setOf(Sensor.Camera), privateTab)
    check(camera(false) == "allow" && camera(true) == "ask")
    check(Sensor.Location.blocked(this) && !Sensor.Camera.blocked(this))
    check(mediaPolicy("$origin/page") == STOP && mediaPolicy("https://permission.invalid") == PLAY)
    val index = (0 until entries.length()).single { entries.getJSONObject(it).getString("permission") == "camera" }
    val cameraRow = entries.getJSONObject(index)
    fun reject() = check(runCatching { prepareSiteChanges(main, permissions) }.isFailure && camera(false) == "allow")
    for (invalid in listOf("http://permission.invalid", "$origin/path", "https://user@permission.invalid")) {
        cameraRow.put("origin", invalid)
        reject()
    }
    cameraRow.put("origin", origin).put("decision", "allow-once")
    reject()
    entries.remove(index)
    prepareSiteChanges(main, permissions)(this)
    check(camera(false) == "ask" && policy(origin, setOf(Sensor.Microphone), false) == "block")
    check(mediaPolicy(origin) == STOP)
    main.getJSONObject("autoplay").getJSONArray("siteFilters").remove(0)
    prepareSiteChanges(main, permissions)(this)
    check(mediaPolicy(origin) == PLAY && policy(origin, setOf(Sensor.Microphone), true) == "block")
    check(runCatching { prepareSiteChanges(main, JSONObject()) }.isFailure)
}
