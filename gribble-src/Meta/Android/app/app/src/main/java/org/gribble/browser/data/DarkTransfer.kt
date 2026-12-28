package org.gribble.browser.data

import org.gribble.browser.uiText
import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONArray
import org.json.JSONObject
import java.io.InputStream

private const val limit = 8 * 1024 * 1024

internal class DarkImport(input: InputStream) {
    private val result = run {
        val bytes = input.readNBytes(limit + 1)
        require(bytes.size <= limit) { uiText("Choose a settings file up to 8 MiB.") }
        AppearancePolicy.request("import", JSONObject().put("text",bytes.decodeToString(throwOnInvalidSequence=true)))
    }
    private val options = result.getJSONObject("options")
    private val overrides = result.getJSONObject("siteOverrides")
    private val enabled = if (result.has("enabled")) result.getBoolean("enabled") else null
    private val normalized = options.toString()
    private val choices = overrides.toString()
    val summary = buildString {
        appendLine(uiText("Options version %1", options.optInt("version",1)))
        appendLine(uiText("%1 named presets", options.getJSONArray("presets").length()))
        appendLine(uiText("%1 site profiles", options.getJSONArray("customThemes").length()))
        appendLine(uiText("%1 manual site choices", overrides.length()))
        append(when (enabled) {
            true -> uiText("Recolor websites will turn on.")
            false -> uiText("Recolor websites will turn off.")
            null -> uiText("Recolor websites will stay as it is.")
        })
    }
    val notes = result.optJSONArray("diagnostics")?.let { items ->
        // Flat add-on files go through both the options and envelope parsers.
        // The envelope still applies master and override fields.
        val omitted = mutableSetOf<String>()
        val messages = (0 until items.length()).mapNotNull { i ->
            val entry = items.optJSONObject(i) ?: return@mapNotNull items.getString(i).take(500)
            val field = entry.optString("field")
            val message = entry.optString("message")
            if (message.startsWith("Unknown setting") &&
                ((field=="enabled" && enabled!=null) || field=="siteOverrides")) return@mapNotNull null
            if ((message.contains("omitted") || message.contains("ignored")) &&
                field.isNotBlank() && !omitted.add(field)) return@mapNotNull null
            listOf(field,message).filter { it.isNotBlank() }.joinToString(" · ")
                .ifEmpty { entry.toString() }.take(500)
        }
        messages.take(8) + if (messages.size>8) listOf(uiText("Plus %1 more notes.", messages.size-8)) else emptyList()
    }.orEmpty()

    fun applyTo(prefs: UserSettings) {
        prefs.darkOptions = normalized
        prefs.backgroundOnlyHosts = "{}"
        prefs.darkOverrides = choices
        enabled?.let { prefs.darkEnabled = it }
    }
}

internal fun UserSettings.resetDarkOptions() {
    darkOptions = AppearancePolicy.defaults
}

internal fun exportDarkOptions(options: String, enabled: Boolean, overrides: String): String =
    AppearancePolicy.request("export",JSONObject().put("options",JSONObject(options))
        .put("enabled",enabled).put("siteOverrides",JSONObject(overrides))).getString("text")

internal fun JSONObject.sitePatterns(key: String): List<String> {
    val entries = getJSONArray(key)
    return List(entries.length()) { entries.getString(it) }
}

// Match settings/force-dark.js updateSiteList, preserving unrelated patterns.
internal fun JSONObject.toggleSitePattern(pattern: String, enable: Boolean): JSONObject {
    val target = if (enable) "enabledFor" else "disabledFor"
    val opposite = if (enable) "disabledFor" else "enabledFor"
    val current = sitePatterns(target)
    val updated = JSONObject(toString())
    if (pattern in current) return updated.put(target,JSONArray(current - pattern))
    return updated.put(target,JSONArray((current + pattern).distinct()))
        .put(opposite,JSONArray(sitePatterns(opposite) - pattern))
}
