package org.gribble.browser.data

import org.json.JSONObject
import kotlin.math.max
import kotlin.math.min

internal const val INTENSITY_BASE = 0.65
internal const val SIZE_BASE = 2.3

internal fun Double.gain(base: Double) = this * 100 / base
internal fun Double.rawGain(base: Double) = this * base / 100

internal fun previewPattern(original: String, pattern: String) =
    JSONObject(original).put("pattern",pattern).put("enabled",pattern!="none").toString()

// Explicit endpoints take precedence. Older scenes can store only the variation.
internal fun particleBounds(values: JSONObject, defaults: JSONObject): ClosedFloatingPointRange<Double> {
    val span = values.optDouble("gemSizeVariation",defaults.optDouble("gemSizeVariation",100.0)) * (5.0/9)
    val floor = values.optDouble("gemSizeFloor",max(100.0/6,100-span))
    val ceiling = values.optDouble("gemSizeCeiling",100+span)
    return min(floor,ceiling)..ceiling
}

internal fun tuneBackground(values: JSONObject, defaults: JSONObject, name: String, value: Any) {
    if (name=="gemSizeVariation") {
        values.remove("gemSizeFloor")
        values.remove("gemSizeCeiling")
    } else if (name=="gemSizeFloor" || name=="gemSizeCeiling") {
        val bounds=particleBounds(values,defaults)
        values.put("gemSizeFloor",bounds.start).put("gemSizeCeiling",bounds.endInclusive)
    }
    values.put(name,value)
}

// Copy the control map so an uncommitted preview never changes its source.
internal fun patternEdit(scene: JSONObject, defaults: JSONObject, name: String? = null, value: Any? = null): JSONObject {
    val key = scene.getString("pattern")
    val controls = JSONObject(scene.getJSONObject("controls").toString())
    if (name == null) controls.remove(key) else {
        val values = controls.optJSONObject(key) ?: JSONObject()
        tuneBackground(values,defaults,name,requireNotNull(value))
        controls.put(key,values)
    }
    return controls
}

internal fun websiteScene(json: String): JSONObject? {
    val scene = JSONObject(json)
    val key = scene.optString("pattern")
    if (!scene.optBoolean("enabled") || key.isEmpty() || key == "none") return null
    val active = scene.optJSONObject("controls")?.optJSONObject(key)
    return scene.put("controls",JSONObject().put(key,active))
}

internal fun websitePatternOptions(json: String, enabled: Boolean): String {
    val options = JSONObject(json)
    options.getJSONObject("theme").put("useBrowserBackground",enabled)
    return normalizedWebsiteOptions(options)
}

internal fun websiteDetectionOptions(json: String, enabled: Boolean): String =
    normalizedWebsiteOptions(JSONObject(json).put("detectDarkTheme",enabled))

private fun normalizedWebsiteOptions(options: JSONObject): String =
    org.gribble.browser.engine.AppearancePolicy.request("normalize", JSONObject().put("options",options))
        .getJSONObject("options").toString()
