package org.gribble.browser

import org.gribble.browser.data.*
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun dashboardTransferChecks(model: BrowserModel) {
    val prefs=model.settings
    prefs.resetDashboard()
    prefs.notes="Regular note 🐝"
    model.transientNotes="No-history note"
    prefs.favoriteSource="custom"
    prefs.customFavorites="Settings | about:settings\nExample | example.invalid"
    prefs.favoriteEntries=""
    val migrated=prefs.customLinks()
    check(migrated.first().url=="about:settings" && migrated.last().url=="https://example.invalid")
    prefs.saveLinks(migrated.reversed())
    prefs.weatherOptions="""{"temperatureUnit":"fahrenheit","location":{"name":"Cleveland","latitude":41.5,"longitude":-81.7}}"""
    prefs.showWeather=false
    prefs.moveWidget(Widget.Notes,Widget.Clock)
    prefs.showNotes=true
    prefs.favoritesPosition="3"
    val initial=prefs.exportDashboard()
    check(AppearancePolicy.validDashboard(initial))
    check(!initial.decodeToString().contains("No-history note"))
    val draft=DashboardImport(initial)
    check(draft.city=="Cleveland" && draft.links.first().id==migrated.last().id)
    check(draft.hasNotes && draft.pattern.isNotEmpty())
    fun modified(edit: (JSONObject)->Unit)=JSONObject(initial.decodeToString()).apply(edit).toString().toByteArray()
    for (bad in listOf(ByteArray(65537),byteArrayOf(0),modified { it.put("version",4) },
        modified { it.getJSONArray("widgets").getJSONObject(0).put("width",3) },
        modified { it.getJSONArray("favorites").getJSONObject(0).put("url","javascript:alert(1)") },
        modified { it.getJSONObject("effects").put("color","#abc") },
        modified { it.getJSONObject("weather").getJSONObject("location").put("latitude",91) })) {
        check(!AppearancePolicy.validDashboard(bad))
        check(runCatching { DashboardImport(bad) }.isFailure)
    }
    check(runCatching { DashboardImport(modified { it.getJSONArray("favorites").getJSONObject(0).put("url","https://user@site.invalid/") }) }.isFailure)
    prefs.notes="unsaved"
    prefs.background=JSONObject(prefs.background).put("lowMotion",true).put("pattern","rain").toString()
    prefs.resetDashboard()
    draft.applyTo(prefs,false)
    check(JSONObject(prefs.weatherOptions).isNull("location"))
    check(JSONObject(prefs.background).getBoolean("lowMotion"))
    check(prefs.notes=="Regular note 🐝" && prefs.widgets.first()==Widget.Notes && Widget.Notes.full(prefs))
    draft.applyTo(prefs,true)
    val saved=UserSettings(model.getApplication())
    check(saved.customLinks()==migrated.reversed() && saved.favoriteSource=="custom")
    check(saved.exportDashboard().contentEquals(initial))
    val first=migrated.first()
    prefs.saveLinks(listOf(first,first.copy(id="other",title="Another title")))
    check(prefs.favorites(emptyList()).map { it.title }==listOf(first.title,"Another title"))
    prefs.notes=""
    model.transientNotes=""
    prefs.weatherOptions="{}"
    prefs.resetDashboard()
}
