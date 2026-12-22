package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.*
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

@Composable
internal fun DashboardSettings(model: BrowserModel) {
    val prefs = model.settings
    Section("Dashboard widgets") {
        Note(uiText("Choose what appears on New Tab. Half-width widgets fill the shorter column on wide screens."))
        val widgets = prefs.widgets
        for ((i,widget) in widgets.withIndex()) key(widget) {
            val checked = widget.toggle.get(prefs)
            Row(verticalAlignment=Alignment.CenterVertically) {
                Checkbox(checked,{ widget.toggle.set(prefs,it) })
                Text(widget.title,Modifier.weight(1f),color=Design.chrome().text)
                IconButton(enabled=i>0,onClick={prefs.moveWidget(widget,widgets[i-1])}) {
                    Icon(Icons.Default.KeyboardArrowUp,uiText("Move %1 up", widget.title))
                }
                IconButton(enabled=i<widgets.lastIndex,onClick={prefs.moveWidget(widget,widgets[i+1])}) {
                    Icon(Icons.Default.KeyboardArrowDown,uiText("Move %1 down", widget.title))
                }
            }
            if (checked) {
                val full = widget.full(prefs)
                Row(Modifier.fillMaxWidth().padding(start=12.dp),horizontalArrangement=Arrangement.spacedBy(8.dp)) {
                    FilterChip(!full,{ if (full) widget.resize(prefs) },{ Text(uiText("Half width")) })
                    FilterChip(full,{ if (!full) widget.resize(prefs) },{ Text(uiText("Full width")) })
                }
                if (widget == Widget.Notes) Note(uiText("No-history notes disappear when the last no-history tab closes."))
            }
            if (widget == Widget.Weather) {
                Note(uiText("City searches and forecasts use Open-Meteo. Choose a city on the dashboard. Hidden in no-history tabs."))
                if (prefs.weatherOptions != "{}") TextButton(onClick={prefs.weatherOptions="{}"}) { Text(uiText("Forget weather location and units")) }
            }
            HorizontalDivider()
        }
        Toggle(uiText("Dashboard search"),prefs.searchDashboard) { prefs.searchDashboard = it }
        TextButton(onClick={prefs.resetDashboard()}) { Text(uiText("Restore dashboard layout")) }
    }
    Section("Favorites") {
        Toggle(uiText("Show favorites"),prefs.showBookmarksOnNewTab) { prefs.showBookmarksOnNewTab = it }
        if (prefs.showBookmarksOnNewTab) {
            Choice(uiText("Source"),prefs.favoriteSource,mapOf("all" to uiText("All bookmarks"),"folder" to uiText("Bookmark folder"),
                "custom" to uiText("Custom links"))) { prefs.favoriteSource=it }
            MostVisitedPicker(model)
            when (prefs.favoriteSource) {
                "folder" -> {
                    val folders = (listOf("") + model.library.bookmarks.map { it.folder }).distinct()
                    Choice(uiText("Folder"),prefs.favoriteFolder,folders.associateWith { it.ifEmpty { uiText("Bookmarks bar") } }) {
                        prefs.favoriteFolder=it
                    }
                    if (prefs.favoriteFolder !in folders) Note(uiText("This folder has no bookmarks."))
                }
                "custom" -> FavoriteManager(model)
            }
        }
    }
    DashboardFiles(model)
}
