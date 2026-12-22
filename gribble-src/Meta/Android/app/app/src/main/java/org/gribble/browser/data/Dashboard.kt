package org.gribble.browser.data

import org.gribble.browser.uiText
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.engine.httpsOrigin

internal enum class Widget(private val english: String, val toggle: kotlin.reflect.KMutableProperty1<UserSettings,Boolean>) {
    Clock("Clock", UserSettings::showClock),
    Blocking("Content blocking", UserSettings::blockingSummary),
    Resources("Browser resources", UserSettings::showResources),
    Stacks("Open stacks", UserSettings::showStacks),
    Notes("Notes", UserSettings::showNotes),
    Weather("Weather", UserSettings::showWeather);

    val title: String get() = uiText(english)

    fun visible(prefs: UserSettings, privateTab: Boolean) =
        toggle.get(prefs) && !(privateTab && this == Weather)

    fun full(prefs: UserSettings) = name in prefs.wideWidgets.split(',')
    fun resize(prefs: UserSettings) {
        prefs.wideWidgets = entries.filter { if (it == this) !full(prefs) else it.full(prefs) }.joinToString(",") { it.name }
    }
}

internal val UserSettings.widgets: List<Widget>
    get() = (widgetOrder.split(',').mapNotNull { name -> Widget.entries.find { it.name == name } } + Widget.entries).distinct()

internal fun UserSettings.moveWidget(widget: Widget, destination: Widget) {
    val list = widgets.toMutableList()
    val index = list.indexOf(destination)
    list.remove(widget)
    list.add(index,widget)
    widgetOrder = list.joinToString(",") { it.name }
}

internal fun UserSettings.resetDashboard() {
    WidgetLayout.defaults.applyTo(this)
    showBookmarksOnNewTab = true
    favoriteSource = "all"
    searchDashboard = false
}

internal fun dashboardAddress(raw: String) = BrowserModel.addressFrom(raw)?.takeIf { httpsOrigin(it) != null }

internal fun UserSettings.newTabTarget(): String? = when (newTabMode) {
    "homepage" -> startupAddress(homepage)?.takeUnless { it == "about:newtab" }
    "specific" -> startupAddress(newTabAddress)?.takeUnless { it == "about:newtab" }
    "blank" -> "about:blank"
    else -> null
}

internal data class Favorite(val title: String, val url: String)
internal fun UserSettings.favorites(bookmarks: List<BookmarkItem>): List<Favorite> =
    if (favoriteSource == "custom") customLinks().filter { it.valid() }
        .map { Favorite(it.title,requireNotNull(favoriteAddress(it.url))) }
        .let { if (favoriteEntries.isBlank()) it.distinctBy { site -> site.url } else it }
    else bookmarks.asSequence().filter { favoriteSource != "folder" || it.folder == favoriteFolder }
        .map { Favorite(it.title.ifBlank { it.url },it.url) }.take(64).toList()
