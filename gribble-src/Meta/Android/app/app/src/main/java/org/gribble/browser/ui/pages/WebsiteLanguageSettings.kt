package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowDownward
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.Close
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import java.util.Locale
import org.gribble.browser.data.editorLanguages
import org.gribble.browser.data.validateLanguages
import org.gribble.browser.design.Design
import org.gribble.browser.engine.profileHeadersSupported
import org.gribble.browser.model.BrowserModel

@Composable
internal fun WebsiteLanguageSettings(model: BrowserModel) {
    val prefs = model.settings
    val languages = prefs.editorLanguages()
    val device = prefs.websiteLanguages.isEmpty()
    val c = Design.chrome()
    var adding by remember { mutableStateOf(false) }
    fun change(tags: List<String>?) {
        prefs.websiteLanguages = tags?.let { prefs.validateLanguages(it) }.orEmpty()
        model.engine.updateViews()
    }
    Section("Website languages") {
        Note(if (device) uiText("WebView tabs use system defaults. Gribble starts with the device languages shown here. Reload after changes.")
            else uiText("Sites can choose the first language they support. Reload open pages after changing."))
        if (!profileHeadersSupported()) Note(uiText("This WebView can send the list on direct address loads. Other requests may use device languages."))
        languages.forEachIndexed { index, tag ->
            val title = Locale.forLanguageTag(tag).displayName
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(title, color = c.text, style = Design.Font.body)
                    Note(tag)
                }
                fun move(delta: Int) {
                    val next = languages.toMutableList()
                    next.add(index + delta, next.removeAt(index))
                    change(next)
                }
                IconButton(enabled = index > 0, onClick = { move(-1) }) {
                    Icon(Icons.Default.ArrowUpward,uiText("Move %1 up", title))
                }
                IconButton(enabled = index < languages.lastIndex, onClick = { move(1) }) {
                    Icon(Icons.Default.ArrowDownward,uiText("Move %1 down", title))
                }
                IconButton(enabled = languages.size > 1, onClick = { change(languages - tag) }) {
                    Icon(Icons.Default.Close,uiText("Remove %1", title))
                }
            }
        }
        Button(onClick = { adding = true }, enabled = languages.size < prefs.websiteLanguageCatalog.size) {
            Text(uiText("Add language"))
        }
        if (!device) TextButton(onClick = { change(null) }) { Text(uiText("Use device defaults")) }
    }
    if (adding) {
        var query by remember { mutableStateOf("") }
        val choices = remember(languages, Locale.getDefault()) {
            prefs.websiteLanguageCatalog.minus(languages.toSet()).map {
                val locale = Locale.forLanguageTag(it)
                Triple(it,locale.displayName,locale.getDisplayName(locale))
            }.sortedBy { it.second }
        }
        AlertDialog(onDismissRequest = { adding=false }, title = { Text(uiText("Add language")) },
            text = {
                Column {
                    OutlinedTextField(query,{ query=it },label={ Text(uiText("Name or language code")) },singleLine=true)
                    val matches = choices.filter { (tag,title,local) -> "$tag $title $local".contains(query.trim(),true) }
                    if (matches.isEmpty()) Text(uiText("No matching languages"),Modifier.padding(vertical=16.dp))
                    LazyColumn(Modifier.heightIn(max=340.dp)) {
                        items(matches, key={ it.first }) { (tag,title,local) ->
                            Column(Modifier.fillMaxWidth().clickable { change(languages + tag); adding=false }.padding(vertical=10.dp)) {
                                Text(title)
                                Text(if (local == title) tag else "$local · $tag",style=MaterialTheme.typography.bodySmall)
                            }
                        }
                    }
                }
            }, confirmButton={ TextButton(onClick={ adding=false }) { Text(uiText("Cancel")) } })
    }
}
