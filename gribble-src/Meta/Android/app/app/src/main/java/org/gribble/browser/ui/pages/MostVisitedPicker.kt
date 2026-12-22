package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.OpenInNew
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import java.util.UUID

@Composable
internal fun MostVisitedPicker(model: BrowserModel) {
    if (model.activeTab?.isPrivate != false) return
    var open by remember { mutableStateOf(false) }
    var added by remember { mutableStateOf<String?>(null) }
    val prefs = model.settings
    val custom = prefs.favoriteSource == "custom"
    TextButton(onClick = { open = true }) { Text(uiText("Most visited")) }
    if (custom) added?.let { Note(uiText("Added %1 to favorites.", it)) }
    if (!open) return

    val history = model.library.history
    val bookmarks = model.library.bookmarks
    val links = remember(prefs.favoriteEntries, prefs.customFavorites) { prefs.customLinks() }
    val rows = remember(history, bookmarks, links, prefs.favoriteSource, prefs.favoriteFolder) {
        val saved = if (custom) links.map { Favorite(it.title, it.url) }
        else bookmarks.filter { prefs.favoriteSource != "folder" || it.folder == prefs.favoriteFolder }
            .map { Favorite(it.title, it.url) }
        mostVisited(history, saved, privateTab = false)
    }
    val canAdd = custom && links.size < 512
    AlertDialog(onDismissRequest = { open = false }, title = { Text(uiText("Most visited")) }, text = {
        LazyColumn(Modifier.heightIn(max = 440.dp)) {
            item {
                Text(when {
                    rows.isEmpty() -> uiText("No visits outside your favorites in the last 30 days.")
                    !custom -> uiText("Last 30 days. Choose Custom links as your source to add favorites.")
                    !canAdd -> uiText("Your favorites list is full.")
                    else -> uiText("Tap a page to add it to favorites. Based on the last 30 days.")
                }, Modifier.padding(bottom = 12.dp))
            }
            items(rows, key = { it.url }) { site ->
                HorizontalDivider()
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f).clickable(enabled = canAdd, onClickLabel = uiText("Add to favorites")) {
                        if (model.activeTab?.isPrivate == false && prefs.favoriteSource == "custom" &&
                            links == prefs.customLinks() && links.size < 512) {
                            val entry = FavoriteLink(UUID.randomUUID().toString(),site.title,site.url)
                            if (entry.valid()) {
                                prefs.saveLinks(links + entry)
                                added = site.title
                                open = false
                            }
                        }
                    }.padding(vertical = 12.dp)) {
                        Text(site.title, style = MaterialTheme.typography.titleSmall, maxLines = 2, overflow = TextOverflow.Ellipsis)
                        Text(site.url, style = MaterialTheme.typography.bodySmall, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    }
                    IconButton(onClick = {
                        open = false
                        model.openUrl(site.url)
                    }) { Icon(Icons.AutoMirrored.Filled.OpenInNew, uiText("Open %1", site.title)) }
                }
            }
        }
    }, confirmButton = { TextButton(onClick = { open = false }) { Text(uiText("Done")) } })
}
