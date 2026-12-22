package org.gribble.browser

import android.app.Application
import org.gribble.browser.data.*
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.httpsOrigin
import org.json.JSONObject

internal fun darkTransferChecks(app: Application) {
    val prefs = UserSettings(app)
    val before = prefs.darkOptions
    val manual = prefs.darkOverrides
    val master = prefs.darkEnabled
    try {
        val url = "https://theme.invalid/path?secret=token"
        val origin = requireNotNull(httpsOrigin(url))
        check(origin == "https://theme.invalid")
        val base = JSONObject(AppearancePolicy.defaults)
        val enabled = base.toggleSitePattern(origin,true)
        val disabled = enabled.toggleSitePattern(origin,false)
        check(enabled.sitePatterns("enabledFor")==listOf(origin))
        check(disabled.sitePatterns("enabledFor").isEmpty() && disabled.sitePatterns("disabledFor")==listOf(origin))
        check(disabled.toggleSitePattern(origin,false).sitePatterns("disabledFor").isEmpty())
        prefs.darkOptions = disabled.toString()
        prefs.darkEnabled = true
        prefs.darkOverrides = "{}"
        val off = AppearancePolicy.evaluate(app,prefs,url)
        check(!off.getBoolean("enabled") && off.getString("reason")=="disabled-for-site")
        prefs.darkOverrides = """{"theme.invalid":true}"""
        val on = AppearancePolicy.evaluate(app,prefs,url)
        check(on.getBoolean("enabled") && on.getString("reason")=="explicit-host-choice")
        val text = exportDarkOptions(prefs.darkOptions,prefs.darkEnabled,prefs.darkOverrides)
        check("secret" !in text)
        val draft = DarkImport(text.byteInputStream())
        check("1 manual" in draft.summary)
        prefs.resetDarkOptions()
        val saved = UserSettings(app)
        check(saved.darkOptions == AppearancePolicy.defaults && saved.darkEnabled && JSONObject(saved.darkOverrides).getBoolean("theme.invalid"))
        prefs.darkEnabled=false
        prefs.darkOverrides="{}"
        for (input in listOf("[]".byteInputStream(),"""{"format":"unknown"}""".byteInputStream(),
            ByteArray(8*1024*1024+1).inputStream(),byteArrayOf(-1).inputStream())) {
            check(runCatching { DarkImport(input) }.isFailure)
        }
        val addon = DarkImport("""{"theme":{"engine":"cssFilter","mode":1},"enableContextMenus":true}""".byteInputStream())
        check(addon.notes.isNotEmpty())
        val flat = DarkImport("""{"theme":{"mode":1},"enabled":true,"enableContextMenus":true}""".byteInputStream())
        check(flat.notes.size==1 && "enableContextMenus" in flat.notes.single() && "turn on" in flat.summary)
        check(!prefs.darkEnabled && prefs.darkOverrides=="{}" && prefs.darkOptions==AppearancePolicy.defaults)
        addon.applyTo(prefs)
        check(!prefs.darkEnabled && JSONObject(prefs.darkOptions).getJSONObject("theme").getString("engine")=="cssFilter")
        draft.applyTo(prefs)
        val restored = UserSettings(app)
        check(restored.darkEnabled && JSONObject(restored.darkOverrides).getBoolean("theme.invalid"))
        check(JSONObject(restored.darkOptions).sitePatterns("disabledFor")==listOf(origin))
    } finally {
        prefs.darkOptions=before
        prefs.darkEnabled=master
        prefs.darkOverrides=manual
    }
}
