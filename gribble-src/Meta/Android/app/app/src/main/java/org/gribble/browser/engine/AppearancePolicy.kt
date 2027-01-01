package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.content.Context
import android.content.res.Configuration
import org.gribble.browser.data.appearanceHost
import org.gribble.browser.data.darkChoice
import org.gribble.browser.data.backgroundOnly
import org.gribble.browser.data.UserSettings
import org.json.JSONObject
import java.time.ZonedDateTime
import java.io.File

object AppearancePolicy {
    init { System.loadLibrary("gribble-appearance") }
    private external fun process(input: ByteArray): ByteArray
    external fun validDashboard(input: ByteArray): Boolean
    fun request(operation: String, body: JSONObject = JSONObject()): JSONObject {
        val result = JSONObject(process(body.put("operation", operation).toString().toByteArray()).decodeToString())
        require(result.optBoolean("ok")) { result.optString("error", uiText("Invalid appearance settings")) }
        return result
    }

    val defaults by lazy { request("defaults").getJSONObject("options").toString() }

    internal val currentDataId get() = loaded?.getString("dataId")
    @Volatile private var loaded: JSONObject? = null
    @Synchronized fun data(context: Context): JSONObject {
        loaded?.let { return it }
        Compatibility.read(context)?.let { cached ->
            runCatching {
                Compatibility.nativeRecord(cached,Compatibility.installedAt(context))
                compile(cached)
            }.getOrNull()?.let { loaded = it; return it }
        }
        return bundled(context)
    }

    @Synchronized internal fun stageSiteFixes(context: Context, home: File): String {
        val id = data(context).getString("dataId")
        stageCompatibility(context,home)
        return id
    }

    // Called on a renderer worker. Do not allow an old
    // desktop-editor copy to survive a reset or corrupt Android cache.
    @Synchronized internal fun stageCompatibility(context: Context, home: File) {
        val file = home.resolve("XDG_DATA_HOME/Ladybird/Appearance/force-dark-data.json")
        java.nio.file.Files.deleteIfExists(file.toPath())
        java.nio.file.Files.deleteIfExists(file.resolveSibling("force-dark-last-check.json").toPath())
        val cached = Compatibility.read(context) ?: return
        val revision = data(context).getString("revision")
        if (revision == "Bundled" || cached.optString("revision") != revision) return
        val record = runCatching {
            Compatibility.nativeRecord(cached,Compatibility.installedAt(context))
        }.getOrNull() ?: return
        file.parentFile!!.mkdirs()
        file.writeBytes(record)
    }

    private fun compile(data: JSONObject) = request("loadData",JSONObject().put("files",data.getJSONObject("files")))
        .put("revision",data.getString("revision"))

    fun update(context: Context, progress: (Int) -> Unit = {}): JSONObject {
        val current = data(context)
        val fetched = Compatibility.download(current.getString("revision"),progress) ?: return current
        progress(7)
        return install(context,fetched)
    }

    @Synchronized internal fun install(context: Context, data: JSONObject): JSONObject {
        Compatibility.nativeRecord(data,System.currentTimeMillis())
        val compiled = compile(data)
        try {
            Compatibility.store(context,data)
        } catch (error: Exception) {
            loaded = null
            data(context)
            throw error
        }
        loaded = compiled
        return compiled
    }

    @Synchronized fun reset(context: Context): JSONObject {
        val result = bundled(context)
        Compatibility.clear(context)
        return result
    }

    private fun bundled(context: Context): JSONObject {
        val files = JSONObject()
        val assets = context.assets
        for (name in assets.list("dark-appearance").orEmpty()) {
            if (name.endsWith(".config") || name.endsWith(".drconf")) {
                files.put(name, assets.open("dark-appearance/$name").bufferedReader().use { it.readText() })
            }
        }
        return request("loadData", JSONObject().put("files", files)).put("revision","Bundled").also { loaded = it }
    }

    fun clock(context: Context, options: JSONObject, now: ZonedDateTime = ZonedDateTime.now()): JSONObject {
        val night = context.resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK
        return JSONObject().put("options", options)
            .put("systemDark", night == Configuration.UI_MODE_NIGHT_YES)
            .put("localMinutes", now.hour * 60 + now.minute)
            .put("utcMillis", now.toInstant().toEpochMilli())
            .put("timezoneOffsetMinutes", now.offset.totalSeconds / 60)
    }

    @Synchronized fun evaluate(context: Context, prefs: UserSettings, url: String, privateTab: Boolean = false,
                               includeThemeSource: Boolean = false): JSONObject {
        val query = clock(context, JSONObject(prefs.darkOptions))
            .put("enabled", prefs.darkEnabled).put("dataId", data(context).getString("dataId"))
            .put("url", url).put("isTopFrame", true)
        appearanceHost(url)?.let { prefs.darkChoice(it,privateTab) }?.let { query.put("hostOverride",it) }
        if (includeThemeSource) query.put("includeThemeSource",true)
        val result = request("evaluate", query).put("systemDark",query.getBoolean("systemDark"))
        if (appearanceHost(url)?.let { prefs.backgroundOnly(it,privateTab) } == true) {
            // Keep the resolved backdrop palette, never send a filter or custom CSS in this mode.
            return JSONObject().put("enabled",true).put("engine","backgroundOnly")
                .put("theme",result.getJSONObject("theme"))
        }
        return result
    }
}

object SceneAssets {
    private val cache = java.util.concurrent.ConcurrentHashMap<String,String>()
    fun read(context: Context, name: String): String =
        cache.computeIfAbsent(name) { context.assets.open(it).bufferedReader().use { stream -> stream.readText() } }

    fun sprites(context: Context, scene: JSONObject): String =
        if (scene.optString("pattern") in setOf("clanker-emoji-drift","clanker-emoji-rain","clanker-matrix-rain") ||
            (scene.optString("pattern") == "clanker-starfield" &&
                scene.optJSONObject("controls")?.optJSONObject("clanker-starfield")?.optString("headStyle") == "emoji"))
            read(context, "sprites.json") else "null"
}
