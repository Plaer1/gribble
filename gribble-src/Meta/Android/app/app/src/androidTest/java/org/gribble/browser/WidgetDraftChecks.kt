package org.gribble.browser

import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun widgetDraftChecks(prefs: UserSettings) {
    val seed = WidgetLayout.editorSeed(prefs)
    check(seed.keys().asSequence().toSet() == setOf("defaults","titles","layout"))
    check(seed.getJSONObject("titles").length() == Widget.entries.size)
    val original = seed.getString("layout")
    check(WidgetLayout.parse(original).encode() == original)
    val draft = PhoneControls()
    val defaults = seed.getString("defaults")
    val reordered = "Notes10,Clock11,Blocking00,Resources10,Stacks01,Weather11"
    check(draft.stage("phone-control/widgets/$reordered"))
    for (invalid in listOf("",defaults + ",Notes10",defaults.substringAfter(','),
        defaults.replace("Clock","Weather"),defaults.replace("Notes","Other"),
        defaults.replace("Clock10","Clock12"),reordered + "/x","a".repeat(257))) {
        check(!draft.stage("phone-control/widgets/$invalid"))
        check(runCatching { PhoneControls.prepare(JSONObject().put("widgets",invalid).toString()) }.isFailure)
    }
    check(JSONObject(draft.result()).getString("widgets") == reordered)
    check(WidgetLayout.current(prefs).encode() == original)
    check(draft.stage("phone-control/widgets/$defaults"))
    check(JSONObject(draft.result()).getString("widgets") == defaults)
}

internal fun widgetApplyChecks(model: BrowserModel) {
    val prefs = model.settings
    val original = WidgetLayout.current(prefs)
    val favorites = prefs.showBookmarksOnNewTab
    val retained = listOf(prefs.notes,prefs.weatherOptions,prefs.favoriteFolder,prefs.favoriteEntries)
    try {
        val draft = PhoneControls()
        check(draft.stage("phone-control/widgets/Notes10,Clock11,Blocking00,Resources10,Stacks01,Weather11"))
        check(draft.stage("phone-control/dashboardFavorites/${!favorites}"))
        val apply = PhoneControls.prepare(draft.result())
        check(WidgetLayout.current(prefs).encode() == original.encode())
        apply(model)
        val saved = UserSettings(model.getApplication())
        check(saved.widgets.first() == Widget.Notes && !Widget.Notes.full(saved))
        check(saved.showNotes && !saved.blockingSummary && Widget.Clock.full(saved))
        check(!Widget.Weather.visible(saved,true) && saved.showWeather)
        check(saved.showBookmarksOnNewTab != favorites)
        check(retained == listOf(saved.notes,saved.weatherOptions,saved.favoriteFolder,saved.favoriteEntries))
    } finally {
        original.applyTo(prefs)
        prefs.showBookmarksOnNewTab = favorites
    }
}
