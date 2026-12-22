package org.gribble.browser.data

import android.content.res.AssetManager
import org.json.JSONArray
import java.util.Locale

internal fun AssetManager.languageCatalog() =
    open("languages.txt").bufferedReader().use { it.readLines().toSet() }

internal fun UserSettings.editorLanguages(locale: Locale = Locale.getDefault()): List<String> {
    if (websiteLanguages.isNotEmpty()) return websiteLanguages.split(',')
    val regional = listOf(locale.language,locale.country).filter(String::isNotEmpty).joinToString("-")
    return listOf(regional,locale.language).distinct().filter { it in websiteLanguageCatalog }
        .ifEmpty { listOf("en-US","en") }
}

internal fun UserSettings.validateLanguages(tags: List<String>): String {
    require(tags.isNotEmpty() && tags.size <= websiteLanguageCatalog.size)
    require(tags.all { it in websiteLanguageCatalog } && tags.distinct().size == tags.size)
    return tags.joinToString(",")
}

internal fun UserSettings.prepareWebsiteLanguages(array: JSONArray): String {
    val tags = List(array.length()) { array.getString(it) }
    val value = validateLanguages(tags)
    // An unrelated change must not pin the initial platform language.
    return if (websiteLanguages.isEmpty() && tags == editorLanguages()) "" else value
}
