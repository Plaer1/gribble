package org.gribble.browser.data

import org.gribble.browser.uiText
import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

/** A detached draft. Desktop stores a copy of a preset's theme on each profile. */
internal class ThemeProfile(source: JSONObject, val preset: Boolean, val index: Int = -1) {
    private val group = if (preset) "presets" else "customThemes"
    private val field = if (preset) "urls" else "url"
    private val original = source.toString()
    private val item = if (index >= 0) source.getJSONArray(group).getJSONObject(index) else JSONObject()
    val name = item.optString("name")
    val patterns = item.optJSONArray(field)?.let { list ->
        List(list.length()) { list.getString(it) }.joinToString("\n")
    }.orEmpty()
    val theme = (item.optJSONObject("theme") ?: source.getJSONObject("theme")).toString()
    val presetId = item.optString("presetId")
    private val id = item.optString("id").ifEmpty { UUID.randomUUID().toString() }

    fun save(label: String, sites: String, colors: String, copiedFrom: String = ""): JSONObject {
        val options = JSONObject(original)
        val list = options.getJSONArray(group)
        val patterns = sites.lines().map(String::trim).filter(String::isNotEmpty).distinct()
        val row = JSONObject().put(field,JSONArray(patterns)).put("theme",JSONObject(colors))
        if (preset) {
            require(label.isNotBlank()) { uiText("Enter a preset name.") }
            row.put("id",id).put("name",label.trim())
        } else {
            require(patterns.isNotEmpty()) { uiText("Enter a site pattern.") }
            for (i in 0 until list.length()) if (i != index) {
                val existing = list.getJSONObject(i).getJSONArray(field)
                for (j in 0 until existing.length()) {
                    val pattern = existing.getString(j)
                    require(pattern !in patterns || pattern in this.patterns.lines()) {
                        uiText("An existing profile uses %1. Edit that profile instead.", pattern)
                    }
                }
            }
            if (copiedFrom.isNotEmpty()) row.put("presetId",copiedFrom)
        }
        if (index < 0) list.put(row) else list.put(index,row)
        return normalize(options)
    }

    fun move(delta: Int): JSONObject {
        require(delta == -1 || delta == 1)
        val options = JSONObject(original)
        val rows = options.getJSONArray(group)
        val target = index + delta
        require(index in 0 until rows.length() && target in 0 until rows.length())
        val other = rows.getJSONObject(target)
        rows.put(target,rows.getJSONObject(index))
        rows.put(index,other)
        return normalize(options)
    }

    fun remove(): JSONObject {
        require(index >= 0)
        val options = JSONObject(original)
        options.getJSONArray(group).remove(index)
        if (preset) {
            val profiles = options.getJSONArray("customThemes")
            for (i in 0 until profiles.length()) {
                val profile = profiles.getJSONObject(i)
                if (profile.optString("presetId")==id) profile.remove("presetId")
            }
        }
        return normalize(options)
    }

    private fun normalize(options: JSONObject) =
        AppearancePolicy.request("normalize",JSONObject().put("options",options)).getJSONObject("options")
}

internal data class ThemeMatch(val preset: Boolean, val index: Int, val pattern: String, val name: String)

internal fun JSONObject.themeMatch(source: JSONObject?): ThemeMatch? {
    val group = source?.optString("group") ?: return null
    if (group != "customThemes" && group != "presets") return null
    val preset = group == "presets"
    val index = source.optInt("index",-1)
    val row = optJSONArray(group)?.optJSONObject(index) ?: return null
    val patterns = row.optJSONArray(if (preset) "urls" else "url") ?: return null
    val pattern = patterns.optString(source.optInt("pattern",-1))
    if (pattern.isEmpty()) return null
    return ThemeMatch(preset,index,pattern,row.optString("name"))
}
