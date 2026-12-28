package org.gribble.browser.data

import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.writeNativeElements
import org.json.JSONObject

// Only the fields shared with LibWebView/Settings.cpp enter this draft.
// Site choices for private tabs live exclusively in the running browser.
internal fun UserSettings.nativeWebsiteSettings(privateTab: Boolean = false): JSONObject {
    val scene = JSONObject(background)
    val appearance = JSONObject()
        .put("interfaceTheme", appearance)
        .put("websiteColorScheme", websiteScheme)
        .put("colorTheme", colorTheme)
        .put("reducedEmojis", reducedEmojis)
        .put("lowMotion", scene.optBoolean("lowMotion"))
        .put("browserFontFamily", desktopFonts[interfaceFont])
        .put("browserFontSize", interfaceSize.toIntOrNull())
        .put("density", if (compact) "compact" else "regular")
        .put("chromeRoundness", roundness.toInt())
        .put("specifyEdgeHardness", customEdges)
        .put("showHomeButton", showHome)
        .put("alwaysShowScrollbars", pinScrollbars)
        .put("brandBandBelowTabs", showBand)
        .put("newTabBackground", scene.apply { remove("lowMotion") })
    val content = JSONObject()
        .put("enableForceDark", darkEnabled)
        .put("forceDarkOptions", JSONObject(darkOptions))
        .put("forceDarkPerHost", JSONObject(darkOverrides))
        .put("backgroundOnlyPerHost", JSONObject(backgroundOnlyHosts))
    if (!privateTab) writeNativeElements(content)
    writeToolbar(appearance,content)
    return JSONObject().put("settingsSchemaVersion", 2).put("firstRunComplete", true)
        .put("backgroundNetworking", JSONObject().put("enabled", false))
        .put("appearance", appearance).put("content", content)
        .withWebsitePreferences(this)
}

private fun JSONObject.withWebsitePreferences(settings: UserSettings): JSONObject = with(settings) {
    this@withWebsitePreferences.put("configVariables", cacheConfig())
        .put("dnsSettings",checkedDns(JSONObject(gribbleDns)))
        .put("languages", org.json.JSONArray(editorLanguages()))
        .put("autoplay", nativeAutoplay())
        .put("globalPrivacyControl", globalPrivacyControl)
}

internal fun UserSettings.websitePreferences() = JSONObject().withWebsitePreferences(this)

internal fun UserSettings.desktopDraft(): JSONObject =
    nativeWebsiteSettings()
        .put("searchEngine", desktopSearch())
        .put("startup", desktopStartup())
        .put("configVariables", diagnosticOptions())
        .put("crashReportSending", if (reviewSince > 0) "ask" else "never")
        .put("contentBlockers", desktopBlocking())
        .put("tabs", desktopTabs()).also { writeSitePolicies(it) }

internal fun UserSettings.prepareDesktopChanges(draft: JSONObject, permissions: JSONObject, patterns: Set<String>, background: String): UserSettings.() -> Unit {
    require(draft.getInt("settingsSchemaVersion") == 2)
    val applySearch = prepareSearchChanges(draft.getJSONObject("searchEngine"))
    val applyStartup = prepareStartupChanges(draft.getJSONObject("startup"))
    val languages = prepareWebsiteLanguages(draft.getJSONArray("languages"))
    val gpc = draft.getBoolean("globalPrivacyControl")
    val dns = checkedDns(draft.getJSONObject("dnsSettings")).toString()
    val applyDiagnostics = prepareDiagnostics(draft)
    val applySites = prepareSiteChanges(draft, permissions)
    val applyBlocking = prepareBlockingChanges(draft.getJSONObject("contentBlockers"))
    val applyTabs = prepareTabChanges(draft.getJSONObject("tabs"))
    val a = draft.getJSONObject("appearance")
    val content = draft.getJSONObject("content")
    val applyToolbar = prepareToolbar(a,content)
    val mode = a.getString("interfaceTheme")
    require(mode in setOf("light", "dark", "system"))
    val website = a.getString("websiteColorScheme")
    require(website in setOf("light", "dark", "system"))
    val palette = a.getString("colorTheme")
    val reduced = a.getBoolean("reducedEmojis")
    val density = a.getString("density")
    require(density in setOf("compact", "regular"))
    val font = if (!a.has("browserFontFamily")) "theme" else
        desktopFonts.entries.find { it.value.equals(a.getString("browserFontFamily"), ignoreCase = true) }?.key
    val size = if (a.has("browserFontSize")) a.getInt("browserFontSize").also { require(it in 10..24) }.toString() else ""
    val radius = a.getInt("chromeRoundness")
    require(radius in 0..100)
    val edges = a.getBoolean("specifyEdgeHardness")
    val home = a.getBoolean("showHomeButton")
    val bars = a.getBoolean("alwaysShowScrollbars")
    val band = a.getBoolean("brandBandBelowTabs")
    val next = a.getJSONObject("newTabBackground")
    require(next.getString("pattern") in patterns)
    require(next.getDouble("intensity") in 0.0..1.0 && next.getDouble("size") in 0.25..3.0)
    val scene = JSONObject(background)
    for (key in listOf("baseColor","color")) {
        val value = next.optString(key)
        require(value.isEmpty() || value.matches(Regex("#[a-fA-F0-9]{6}")))
        scene.put(key,value)
    }
    for (key in listOf("pattern","intensity","size")) scene.put(key,next.get(key))
    scene.put("enabled",next.getBoolean("enabled"))
        .put("controls",next.optJSONObject("controls") ?: JSONObject())
        .put("lowMotion",a.getBoolean("lowMotion"))
    val enabled = content.getBoolean("enableForceDark")
    val overrides = content.getJSONObject("forceDarkPerHost")
    val only = content.optJSONObject("backgroundOnlyPerHost") ?: JSONObject()
    val backgrounds = JSONObject()
    for (host in only.keys()) {
        if (only.opt(host) == true && overrides.opt(host) == false) backgrounds.put(host,true)
    }
    require(overrides.keys().asSequence().all { it.isNotBlank() && overrides.get(it) is Boolean })
    val normalized = AppearancePolicy.request("normalize",
        JSONObject().put("options", content.getJSONObject("forceDarkOptions"))).getJSONObject("options")

    // Validate the entire result before touching live state.
    return {
        applyBlocking()
        applySites()
        gribbleDns = dns
        applyDiagnostics()
        applyToolbar()
        globalPrivacyControl = gpc
        websiteLanguages = languages
        applySearch()
        applyStartup()
        applyTabs()
        interfaceSize = size
        if (font != null) interfaceFont = font
        appearance = mode
        websiteScheme = website
        selectColorTheme(palette)
        reducedEmojis = reduced
        compact = density == "compact"
        roundness = radius.toString()
        customEdges = edges
        showHome = home
        pinScrollbars = bars
        showBand = band
        this.background = scene.toString()
        darkOptions = normalized.toString()
        backgroundOnlyHosts = backgrounds.toString()
        darkOverrides = overrides.toString()
        darkEnabled = enabled
    }
}
