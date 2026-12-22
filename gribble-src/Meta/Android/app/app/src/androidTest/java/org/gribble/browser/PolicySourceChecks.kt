package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import org.gribble.browser.data.*
import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONObject

internal fun Instrumentation.policySourceChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val draft = UserSettings(app).desktopDraft()
    val base = JSONObject(AppearancePolicy.defaults)
    val theme = base.getJSONObject("theme").toString()
    val preset = ThemeProfile(base,true).save("Forest","example.com",theme)
    val first = ThemeProfile(preset,false).save("","other.test",theme)
    val options = ThemeProfile(first,false).save("","another.test\nexample.com/docs",theme)
    draft.getJSONObject("content").put("forceDarkOptions",options)
    val saved = runHubEditor(app,ui,draft,"force-dark","policy-source",
        "about:settings?site=https%3A%2F%2Fexample.com#force-dark-controls")
    val result = saved.getJSONObject("content").getJSONObject("forceDarkOptions")
    check(result.getJSONArray("enabledFor").length()==0 && result.getJSONArray("disabledFor").length()==0)
    check(result.getJSONArray("presets").getJSONObject(0).getString("name")=="Forest")
    check(!saved.toString().contains("trial-only"))
    runHubEditor(app,ui,draft,"force-dark","policy-dashboard","about:settings#force-dark-controls")
}
