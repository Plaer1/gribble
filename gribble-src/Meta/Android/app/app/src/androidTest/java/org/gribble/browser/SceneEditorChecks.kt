package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.desktopDraft
import org.gribble.browser.data.desktopPermissions
import org.gribble.browser.data.prepareDesktopChanges
import org.gribble.browser.engine.SceneAssets
import org.json.JSONArray
import org.json.JSONObject

internal fun Instrumentation.sceneEditorChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    val draft = prefs.desktopDraft()
    val catalog = JSONArray(SceneAssets.read(app,"patterns.json"))
    val keys = mutableSetOf<String>()
    val controls = JSONObject()
    for (i in 0 until catalog.length()) {
        val pattern = catalog.getJSONObject(i)
        val name = pattern.getString("key")
        keys.add(name)
        val definitions = pattern.getJSONArray("controls")
        if (definitions.length()==0) continue
        val values = JSONObject()
        for (j in 0 until definitions.length()) {
            val entry = definitions.getJSONObject(j)
            values.put(entry.getString("key"),entry.get("default"))
        }
        controls.put(name,values)
    }
    controls.getJSONObject("clanker-signal-weave").put("snakeSpeed",232.5).put("snakePaintTrail",true)
    controls.getJSONObject("clanker-matrix-rain").put("splashColorVariance",0.32)
    controls.getJSONObject("clanker-emoji-rain").put("splashRainSpeed",0.33)
    val appearance = draft.getJSONObject("appearance").put("interfaceTheme","light")
    appearance.getJSONObject("newTabBackground").put("enabled",true).put("pattern","clanker-lcars").put("controls",controls)
    val saved = runHubEditor(app,ui,draft,"appearance","scene-editor","about:settings?background=1#appearance")
    val before = prefs.background
    val previousTheme = prefs.appearance
    try {
        prefs.prepareDesktopChanges(saved,prefs.desktopPermissions(),keys,before)(prefs)
        val result = JSONObject(prefs.background)
        check(result.getString("pattern")=="clanker-lcars" && result.getBoolean("enabled"))
        val after = result.getJSONObject("controls")
        // Compare every untouched key, including those from inactive patterns.
        controls.remove("clanker-kene-weave")
        controls.remove("clanker-matrix-rain")
        controls.getJSONObject("clanker-starfield").put("projection","perspective").put("heading",345)
            .put("symmetry","kaleidoscope").put("orientation",-45).put("centerX",0.35).put("headStyle","ascii")
        controls.getJSONObject("clanker-signal-weave").put("snakeCount",22).put("signalActivity",75)
        controls.getJSONObject("clanker-lcars").put("mode",3).put("sweepStyle",2).put("visualMode","status-sweep")
            .put("statusSweepDirection","rtl").put("advancedSettings",true)
        controls.getJSONObject("rain").put("speedGain",123.5)
        controls.getJSONObject("clanker-gem-drift").apply {
            remove("gemSizeFloor")
            remove("gemSizeCeiling")
            put("gemSizeVariation",90)
        }
        check(after.length()==controls.length())
        for (pattern in controls.keys()) {
            val expected = controls.getJSONObject(pattern)
            val stored = after.getJSONObject(pattern)
            check(stored.length()==expected.length()) { "Control count for $pattern" }
            for (key in expected.keys()) {
                val value = expected.get(key)
                val actual = stored.get(key)
                check(if (actual is Number && value is Number) actual.toDouble()==value.toDouble() else actual==value) {
                    "$pattern/$key expected $value, stored $actual"
                }
            }
        }
    } finally {
        prefs.background=before
        prefs.appearance=previousTheme
    }
}

internal fun Instrumentation.inlinePreviewChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val draft = UserSettings(app).desktopDraft()
    val appearance = draft.getJSONObject("appearance").put("interfaceTheme","dark").put("lowMotion",true)
    appearance.getJSONObject("newTabBackground").put("enabled",false).put("pattern","clanker-lcars")
        .put("baseColor","#1b1335").put("intensity",0.85).put("size",1.0).put("controls",JSONObject())
    val saved = runHubEditor(app,ui,draft,"appearance","inline-preview","about:settings?background=1#appearance")
        .getJSONObject("appearance").getJSONObject("newTabBackground")
    check(!saved.getBoolean("enabled") && saved.getString("pattern") == "clanker-emoji-drift")
    check(saved.getDouble("intensity") == 0.85 && saved.getDouble("size") == 1.0)
}
