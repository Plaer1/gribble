package org.gribble.browser

import android.content.Context
import org.gribble.browser.engine.ElementRule
import org.gribble.browser.engine.ElementMode
import org.gribble.browser.engine.changeRule
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.nativeWebsiteSettings

internal fun nativePageChecks(context: Context) {
    check(nativeAddress("example.org:8443/test?a=1#part") == "https://example.org:8443/test?a=1#part")
    for (address in listOf("", "http://example.org", "data:text/html,hello", "javascript:alert(1)",
            "https://user:pass@example.org","https://host.invalid:0","https://host.invalid:65536",
            "https://host.invalid/\npath","file:///tmp/a","https://example.org/" + "a".repeat(8192))) {
        check(nativeAddress(address) == null) { address.take(48) }
    }
    val url = "https://example.org/"
    check(context.nativePreview(url,false).getStringExtra("suggestion") == url)
    check(!context.nativePreview(url,true).hasExtra("suggestion"))
    val prefs = UserSettings(context)
    prefs.privateDarkChoices = mapOf("private-test.invalid" to true)
    prefs.privateTextSizes = mapOf("private-test.invalid" to 116)
    val originalLanguages = prefs.websiteLanguages
    val originalScripts = prefs.javaScriptEnabled
    val seed = try {
        prefs.websiteLanguages = "fr-CA,fr,ja,en-US"
        for (enabled in listOf(true, false)) {
            prefs.javaScriptEnabled = enabled
            val launch = ProcessBuilder("hub", "--headless=manual", "about:blank")
            prefs.configureWebsiteScripts(launch)
            check(("--disable-scripting" in launch.command()) == !enabled)
            check(launch.command().last() == "about:blank")
        }
        prefs.nativeWebsiteSettings()
    } finally {
        prefs.websiteLanguages = originalLanguages
        prefs.javaScriptEnabled = originalScripts
    }
    check(seed.getJSONArray("languages").join(",") == "\"fr-CA\",\"fr\",\"ja\",\"en-US\"")
    check(seed.keys().asSequence().toSet() == setOf("settingsSchemaVersion","firstRunComplete",
        "backgroundNetworking","appearance","content","globalPrivacyControl","languages","autoplay","configVariables","dnsSettings"))
    check(seed.getJSONObject("configVariables").keys().asSequence().toSet() == setOf("network.http_cache.maximum_size_mb"))
    check(!seed.getJSONObject("backgroundNetworking").getBoolean("enabled"))
    check(seed.getJSONObject("content").getBoolean("enableForceDark") == prefs.darkEnabled)
    check(!seed.toString().contains("private-test.invalid"))
    val original = seed.toString()
    val style = websiteStyle(seed)
    val draft = PageStyle(style,"test.invalid")
    draft.dark(false)
    check(!draft.enabled)
    draft.pattern("clanker-matrix-rain")
    draft.appearance.put("lowMotion",true)
    draft.theme.put("brightness",125)
    val edited = PageStyle(draft.snapshot(),"test.invalid")
    check(edited.enabled && edited.theme.getBoolean("useBrowserBackground"))
    check(edited.scene.getString("pattern") == "clanker-matrix-rain")
    check(edited.appearance.getBoolean("lowMotion") && edited.theme.getInt("brightness") == 125)
    check(!org.json.JSONObject(draft.snapshot()).has("autoplay"))
    check(PageStyle(style,"test.invalid").snapshot() == style && seed.toString() == original)
    edited.pattern("none")
    check(!edited.scene.getBoolean("enabled") && !edited.theme.getBoolean("useBrowserBackground"))
}

// Manual emulator comparison. Does not navigate until the tester presses Go.
internal fun android.app.Instrumentation.pageArtFixture(context: Context, mode: String, ui: (() -> Unit) -> Unit) {
    val settings = UserSettings(context)
    val options = org.json.JSONObject(org.gribble.browser.engine.AppearancePolicy.defaults)
    options.getJSONObject("theme").put("useBrowserBackground",true).put("mode",1)
    settings.darkOptions = options.put("detectDarkTheme",mode == "native-detect").toString()
    settings.darkEnabled = true
    settings.darkOverrides = "{}"
    if (mode == "native-elements") {
        settings.elementStyles = "{}"
        settings.changeRule("example.com",ElementRule(ElementMode.Background,"p"),true)
        settings.changeRule("other.invalid",ElementRule(ElementMode.Invert,"p"),true)
    }
    val saved = settings.elementStyles
    val still = mode != "native-art" && mode != "native-twemoji"
    val pattern = when (mode) {
        "native-kitchen" -> "clanker-emoji-drift"
        "native-twemoji" -> "clanker-emoji-rain"
        else -> "clanker-matrix-rain"
    }
    val mixes = if (mode == "native-kitchen") 100 else 0
    val controls = if (pattern == "clanker-matrix-rain") "{}"
        else """{"$pattern":{"useOneEmojiPool":false,"emojiKitchenLikelihood":$mixes}}"""
    settings.background = """{"pattern":"$pattern","enabled":true,"baseColor":"#321241","color":"#66ffcc","size":1.0,"intensity":0.95,"controls":$controls,"lowMotion":$still}"""
    val url = if (mode.startsWith("native-script-")) {
        settings.darkEnabled = false
        settings.javaScriptEnabled = mode == "native-script-on"
        settings.websiteLanguages = "fr-CA,fr,ja,en-US"
        "https://www.enable-javascript.com/"
    } else "https://example.com/"
    val activity = startActivitySync(context.nativePreview(url,false)
        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK))
    try {
        repeat(120) {
            Thread.sleep(1000)
            if (activity.isFinishing || activity.isDestroyed) return
        }
        error("Close the preview to finish the fixture")
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
        check(UserSettings(context).elementStyles == saved) { "Session changed saved element styles" }
    }
}
