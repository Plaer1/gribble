package org.gribble.browser

import org.gribble.browser.data.*
import org.json.JSONArray
import java.util.Locale

internal fun websiteLanguageChecks(prefs: UserSettings) = with(prefs) {
    val original = websiteLanguages
    val translation = translateTarget
    try {
        websiteLanguages = ""
        check(websiteLanguageCatalog.size >= 150)
        check(editorLanguages(Locale.CANADA_FRENCH) == listOf("fr-CA","fr"))
        check(prepareWebsiteLanguages(desktopDraft().getJSONArray("languages")).isEmpty())
        val tags = listOf("fr-CA","fr","ja","en-US")
        websiteLanguages = prepareWebsiteLanguages(JSONArray(tags))
        check(websiteLanguages == "fr-CA,fr,ja,en-US")
        val draft = desktopDraft().getJSONArray("languages")
        check(List(draft.length()) { draft.getString(it) } == tags)
        for (invalid in listOf(emptyList(),listOf("en","en"),listOf("en\r\nOther: test"),listOf("unknown"))) {
            check(runCatching { prepareWebsiteLanguages(JSONArray(invalid)) }.isFailure)
        }
        check(translateTarget == translation && editorLanguages() == tags)
    } finally {
        websiteLanguages = original
    }
}
