package org.gribble.browser.downloads

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import org.json.JSONObject

/** Only regular settings persist. A private session starts from safe defaults. */
internal object DownloadSettings {
    private const val FILE = "download_settings"
    private const val RECORD = "v1"
    private var temporary: String? = null
    private val switches = mapOf(
        "askWhereToSave" to true, "rememberDirectory" to false,
        "completionNotifications" to true, "soundNotifications" to false, "showURL" to true,
        "openManagerOnQueue" to true, "startPaused" to false,
        "wifiOnly" to false, "allowMetered" to true, "allowRoaming" to false, "chargingOnly" to false,
        "torrentEnabled" to true, "torrentStartPaused" to false, "torrentResume" to false,
        "torrentUpload" to false, "torrentSeed" to false, "torrentDHT" to true,
        "torrentLSD" to false, "torrentPEX" to false, "torrentIPv4Only" to false,
        "torrentTrackers" to true
    )
    val numbers = mapOf(
        "globalLimit" to (4 to 1..16), "perHostLimit" to (2 to 1..8),
        "retryCount" to (5 to 0..10), "retryDelayMs" to (1000 to 100..60000),
        "torrentActive" to (2 to 1..16), "torrentPeers" to (50 to 1..1000),
        "torrentDownloadKiB" to (0 to 0..4194303), "torrentUploadKiB" to (0 to 0..4194303),
        "torrentMinutes" to (60 to 0..525600), "torrentPort" to (0 to 0..65535)
    )
    private val directories = setOf("saveDirectory","torrentDirectory")
    private val localOnly = directories + setOf("hostLimits","torrentResume","torrentUpload","torrentSeed",
        "torrentLSD","torrentPEX","torrentPort","allowMetered","allowRoaming","askWhereToSave")

    private fun defaults() = JSONObject().apply {
        switches.forEach { (k,v) -> put(k,v) }
        numbers.forEach { (k,v) -> put(k,v.first) }
        directories.forEach { put(it,"") }
        put("torrentRatio",1.0)
        put("hostLimits",JSONObject())
        put("mask","*name*.*ext*")
        put("torrentTCP",true)
        put("torrentUTP",false)
        put("torrentUPnP",false)
    }

    private fun permitted(key: String, value: Any): Boolean = when (key) {
        in switches -> value is Boolean
        in numbers -> value is Int && value in numbers.getValue(key).second
        in directories -> value is String && (value == "" || (value.length <= 4096 &&
            Uri.parse(value).let { it.scheme == "content" && DocumentsContract.isTreeUri(it) }))
        "torrentRatio" -> value is Number && value.toDouble() in 0.0..1000.0
        "mask" -> value is String && value.length in 1..200 && value.isNotBlank() &&
            value.none { it.isISOControl() || it == '/' || it == '\\' } && value !in listOf(".","..")
        "hostLimits" -> value is JSONObject && value.length() <= 128 && value.keys().asSequence().all {
            it.length in 1..253 && it.matches(Regex("[a-z0-9.-]+")) && value.opt(it) is Int && value.getInt(it) in 1..8
        }
        else -> false
    }

    @Synchronized
    fun read(context: Context, privateSession: Boolean = false): JSONObject {
        val raw = if (privateSession) temporary else context.getSharedPreferences(FILE,Context.MODE_PRIVATE).getString(RECORD,null)
        val result = defaults()
        if (raw != null) {
            val stored = runCatching { JSONObject(raw) }.getOrNull() ?: return result
            for (key in stored.keys()) if (permitted(key,stored.get(key))) result.put(key,stored.get(key))
        }
        return result
    }

    private fun persist(context: Context, privateSession: Boolean, json: JSONObject) {
        if (!json.getBoolean("torrentUpload")) json.put("torrentSeed",false)
        if (privateSession) temporary = json.toString()
        else context.getSharedPreferences(FILE,Context.MODE_PRIVATE).edit().putString(RECORD,json.toString()).apply()
    }

    @Synchronized
    fun set(context: Context, privateSession: Boolean, key: String, value: Any) {
        require(permitted(key,value))
        persist(context,privateSession,read(context,privateSession).put(key,value))
    }

    @Synchronized
    fun reset(context: Context, privateSession: Boolean) = persist(context,privateSession,defaults())

    @Synchronized
    fun endPrivateSession() { temporary = null }

    fun export(context: Context): String {
        val prefs = read(context)
        val safe = JSONObject()
        for (k in prefs.keys()) if (k !in localOnly && permitted(k,prefs.get(k))) safe.put(k,prefs.get(k))
        return JSONObject().put("format","gribble-download-settings-v1").put("preferences",safe).toString(2)
    }

    fun previewImport(raw: String): JSONObject {
        val doc = JSONObject(raw)
        require(doc.getString("format") == "gribble-download-settings-v1")
        val patch = doc.getJSONObject("preferences")
        require(patch.length() > 0)
        for (k in patch.keys()) require(k !in localOnly && permitted(k,patch.get(k)))
        return patch
    }

    @Synchronized
    fun applyImport(context: Context, patch: JSONObject) {
        val prefs = read(context)
        for (k in patch.keys()) {
            require(k !in localOnly && permitted(k,patch.get(k)))
            prefs.put(k,patch.get(k))
        }
        persist(context,false,prefs)
    }
}
