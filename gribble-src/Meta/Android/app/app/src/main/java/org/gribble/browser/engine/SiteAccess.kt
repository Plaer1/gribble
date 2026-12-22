package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.Manifest.permission
import android.webkit.PermissionRequest
import android.webkit.WebView
import androidx.compose.runtime.*
import org.gribble.browser.data.UserSettings
import org.json.JSONObject
import java.net.URI

internal enum class Sensor(private val english: String, val androidPermission: String) {
    Camera("Camera",permission.CAMERA),
    Microphone("Microphone",permission.RECORD_AUDIO),
    Location("Approximate location",permission.ACCESS_COARSE_LOCATION);

    val title: String get() = uiText(english)

    fun blocked(settings: UserSettings) = name in settings.blockedSensors.split(',')
    fun setBlocked(settings: UserSettings, block: Boolean) {
        settings.blockedSensors = entries.filter { if (it == this) block else it.blocked(settings) }.joinToString(",") { it.name }
    }
}

internal fun UserSettings.decisions() = runCatching { JSONObject(siteDecisions) }.getOrElse { JSONObject() }

internal fun UserSettings.setDecision(origin: String, sensors: Set<Sensor>, choice: String) {
    val all = decisions()
    val site = all.optJSONObject(origin) ?: JSONObject()
    sensors.forEach { if (choice == "ask") site.remove(it.name) else site.put(it.name,choice) }
    if (site.length() == 0) all.remove(origin) else all.put(origin,site)
    siteDecisions = all.toString()
}

internal fun httpsOrigin(url: String?): String? = runCatching {
    val uri = URI(url ?: return null)
    if (!uri.scheme.equals("https", true) || uri.rawUserInfo != null || uri.port > 65535) return null
    val host = uri.host?.lowercase() ?: return null
    "https://" + host + if (uri.port in listOf(-1,443)) "" else ":" + uri.port
}.getOrNull()

internal fun UserSettings.policy(origin: String, sensors: Set<Sensor>, privateTab: Boolean): String {
    val site = decisions().optJSONObject(origin)
    if (sensors.isEmpty() || sensors.any { it.blocked(this) || site?.optString(it.name) == "block" }) return "block"
    if (!privateTab && sensors.all { site?.optString(it.name) == "allow" }) return "allow"
    return "ask"
}

internal class SiteAccess {
    class Request(val view: WebView, val token: PermissionRequest?, val origin: String, val sensors: Set<Sensor>,
                  val privateTab: Boolean, val valid: () -> Boolean, val reply: (Boolean) -> Unit)
    var pending by mutableStateOf<Request?>(null)
        private set
    var foreground: () -> Boolean = { false }

    fun request(view: WebView, token: PermissionRequest?, url: String?, sensors: Set<Sensor>,
                privateTab: Boolean, selected: () -> Boolean, reply: (Boolean) -> Unit) {
        val origin = httpsOrigin(url)
        val valid = { foreground() && selected() && view.isShown && origin == httpsOrigin(view.url) }
        if (origin == null || sensors.isEmpty() || pending != null || !valid()) return reply(false)
        pending = Request(view,token,origin,sensors,privateTab,valid,reply)
    }

    fun finish(request: Request, allow: Boolean, remember: Boolean = false, settings: UserSettings? = null) {
        if (pending !== request) return
        pending = null
        val valid = request.valid()
        if (valid && remember && !request.privateTab)
            settings?.setDecision(request.origin,request.sensors,if (allow) "allow" else "block")
        request.reply(valid && allow)
    }

    fun cancel(view: WebView? = null) {
        pending?.takeIf { view == null || it.view === view }?.let { finish(it,false) }
    }

    fun withdrawn(view: WebView, token: PermissionRequest?) {
        pending?.let { if (it.view === view && it.token === token) pending = null }
    }
}
