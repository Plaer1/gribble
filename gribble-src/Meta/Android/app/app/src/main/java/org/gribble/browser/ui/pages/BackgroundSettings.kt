package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.*
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import org.json.JSONArray
import org.json.JSONObject

internal fun JSONArray.objects() = List(length()) { getJSONObject(it) }

@Composable
internal fun BackgroundSettings(model: BrowserModel, patterns: List<JSONObject>, preview: () -> Unit, openDark: () -> Unit) {
    val scene = JSONObject(model.settings.background)
    val key = scene.getString("pattern")
    val item = patterns.first { it.getString("key") == key }
    fun save(name: String, value: Any) {
        model.settings.background = scene.put(name,value).toString()
        model.engine.refreshAppearance()
    }
    Section("Browser background") {
        if (key=="none") Note(uiText("None shows the base color only."))
        else Toggle(uiText("Show pattern"),scene.getBoolean("enabled")) { save("enabled",it) }
        Choice(uiText("Pattern"),key,patterns.associate { it.getString("key") to uiText(it.getString("title")) }) {
            model.settings.background = previewPattern(model.settings.background,it)
            model.engine.refreshAppearance()
        }
        if (key in setOf("clanker-emoji-drift","clanker-emoji-rain")) {
            if (org.gribble.browser.BuildConfig.TWEMOJI_ONLY) {
                Note(uiText("Offline artwork by Twemoji contributors (CC BY 4.0)."))
            } else {
                val pack = org.gribble.renderercheck.KitchenPack.get(androidx.compose.ui.platform.LocalContext.current)
                val count = java.text.NumberFormat.getIntegerInstance().format(pack?.size() ?: 96)
                Note(uiText("%1 Emoji Kitchen combinations available offline.", count))
            }
        }
        if (key == "clanker-emoji-drift" && scene.getBoolean("enabled")) {
            Toggle(uiText("Emoji Drift while loading"),model.settings.loadingWallpaper,
                uiText("When Emoji Drift is on, show it briefly while pages load. Tap to reveal the page.")) {
                model.settings.loadingWallpaper = it
            }
        }
        TextButton(onClick=preview) { Text(uiText("Preview backgrounds")) }
    }
    Section("Color and motion") {
        Ink("Base color",scene.optString("baseColor")) { save("baseColor",it) }
        Ink("Pattern ink",scene.optString("color")) { save("color",it) }
        Note(uiText("100% matches Gribble’s tuned value. Tap a number to enter an exact value."))
        BackgroundGains(scene,set=::save)
        Toggle(uiText("Low motion"),scene.optBoolean("lowMotion"),uiText("Pause background animation.")) { save("lowMotion",it) }
    }
    WebsitePattern(model,scene,openDark)
    if (item.getJSONArray("controls").length()>0) Section(item.getString("title") + " controls") {
        PatternControls(scene,item,save=::save)
    }
}

@Composable
private fun WebsitePattern(model: BrowserModel, scene: JSONObject, openDark: () -> Unit) {
    val prefs = model.settings
    val options = JSONObject(prefs.darkOptions)
    val theme = options.getJSONObject("theme")
    var error by remember { mutableStateOf<String?>(null) }
    fun saveOptions(change: () -> String) {
        runCatching(change).onSuccess {
            error = null
            prefs.darkOptions = it
            model.engine.refreshAppearance()
        }.onFailure { error = it.message ?: uiText("Could not save website background.") }
    }
    Section("Website background") {
        Toggle(uiText("Recolor websites"),prefs.darkEnabled,
            uiText("Use Gribble’s site rules and theme settings."),model::updateForceDark)
        Toggle(uiText("Keep sites’ own dark themes"),options.getBoolean("detectDarkTheme"),
            uiText("Turn this off to show the pattern on sites that already use a dark theme.")) { enabled ->
            saveOptions { websiteDetectionOptions(prefs.darkOptions,enabled) }
        }
        when {
            !scene.optBoolean("enabled") || scene.optString("pattern")=="none" ->
                Note(uiText("Choose a pattern and turn on Show pattern."))
            scene.optString("pattern") == "clanker-emoji-drift" ->
                Note(uiText("Emoji Drift appears automatically on recolored sites."))
            else -> Toggle(uiText("Use browser pattern on recolored websites"),theme.getBoolean("useBrowserBackground"),
                uiText("Site profiles can override this default.")) { enabled ->
                saveOptions { websitePatternOptions(prefs.darkOptions,enabled) }
            }
        }
        error?.let { Note(it) }
        if (!prefs.javaScriptEnabled) Note(uiText("WebView tabs need JavaScript enabled in Permissions to show website backgrounds."))
        if (!prefs.darkEnabled) Note(uiText("Website recoloring is off. Site choices and schedules can still turn it on."))
        TextButton(onClick=openDark) { Text(uiText("Open Dark Reader")) }
    }
}

@Composable
internal fun PatternControls(scene: JSONObject, item: JSONObject, live: Boolean = false, save: (String,Any) -> Unit) {
    val key = item.getString("key")
    val defaults = item.getJSONObject("defaults")
    val values = scene.getJSONObject("controls").optJSONObject(key) ?: JSONObject()
    val bounds = particleBounds(values,defaults)
    fun tune(name: String, value: Any) = save("controls",patternEdit(scene,defaults,name,value))
    val definitions = item.getJSONArray("controls").objects()
    if (definitions.isEmpty()) {
        Note(uiText("This pattern has no extra controls."))
        return
    }
    val advanced = values.optBoolean("advancedSettings",defaults.optBoolean("advancedSettings"))
    for (entry in definitions) {
        if (entry.optString("key") == "useOneEmojiPool") {
            Note(uiText("Emoji Kitchen artwork is used exclusively when available. Otherwise, standard emojis appear."))
            continue
        }
        if (entry.optString("key") == "emojiKitchenLikelihood") continue
        if (entry.optBoolean("advanced") && !advanced || entry.optBoolean("hidden")) continue
        val condition = entry.optJSONObject("showWhen")
        if (condition != null) {
            val depends = condition.getString("key")
            val current = values.opt(depends) ?: defaults.opt(depends) ?: definitions.firstOrNull { it.optString("key") == depends }?.opt("default")
            if (current != condition.get("value")) continue
        }
        val name = entry.getString("key")
        if (key=="clanker-starfield") {
            fun choice(field: String) = values.optString(field,definitions.first { it.getString("key")==field }.getString("default"))
            val perspective = choice("projection")=="perspective"
            when (name) {
                "orientation","folds","animateSymmetry" -> if (!perspective || choice("symmetry")=="none") continue
                "centerX","centerY" -> if (!perspective && choice("center")=="stars" && choice("tunnelBackground")=="none") continue
            }
        }
        val label = uiText(entry.getString("label"))
        val value = values.opt(name) ?: defaults.opt(name) ?: entry.get("default")
        key(key,name) {
            when(entry.optString("type")) {
                "select" -> Choice(label,value.toString(),entry.getJSONArray("options").objects().associate {
                    it.getString("value") to uiText(it.getString("label"))
                }) { tune(name,it) }
                "toggle" -> Toggle(label,value as Boolean) { tune(name,it) }
                else -> if (entry.has("labels")) {
                    val labels = entry.getJSONObject("labels")
                    val current = numberLabel((value as Number).toDouble())
                    val choices = labels.keys().asSequence().sortedBy { it.toInt() }.associateWith { uiText(labels.getString(it)) }
                    Choice(label,current,choices) { tune(name,it.toInt()) }
                } else {
                    val floor=name=="gemSizeFloor"
                    val ceiling=name=="gemSizeCeiling"
                    val min=if (ceiling) bounds.start else entry.getDouble("min")
                    val max=if (floor) bounds.endInclusive else entry.getDouble("max")
                    val current=when {
                        floor -> bounds.start
                        ceiling -> bounds.endInclusive
                        else -> (value as Number).toDouble()
                    }
                    if (name=="gemSizeVariation" && (values.has("gemSizeFloor") || values.has("gemSizeCeiling")))
                        Note(uiText("Changing size variation replaces your minimum and maximum particle sizes."))
                    BackgroundRange(label,current,min,max,entry.optDouble("step",1.0),
                        entry.optString("unit"),entry.optDouble("displayBase",100.0),entry.optBoolean("snap"),entry.optInt("wrap"),live) { tune(name,it) }
                    if (entry.has("help")) Note(entry.getString("help"))
                }
            }
        }
    }
    TextButton(onClick = { save("controls",patternEdit(scene,defaults)) }) { Text(uiText("Reset this pattern")) }
}
