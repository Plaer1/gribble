package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Bookmarks
import androidx.compose.material.icons.filled.ManageSearch
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

@Composable
internal fun BookmarksBar(model: BrowserModel) {
    val prefs = model.settings
    val visible = prefs.bookmarksBar == "always" ||
        (prefs.bookmarksBar == "onNewTabPage" && model.activeTab?.url.isNullOrEmpty())
    if (!visible && !prefs.showTabSearch) return
    val c = Design.chrome()
    Row(Modifier.fillMaxWidth().padding(horizontal=8.dp),verticalAlignment=Alignment.CenterVertically) {
        if (prefs.showTabSearch) TextButton(onClick=model::searchTabs) {
            Icon(Icons.Default.ManageSearch,null,tint=c.icon)
            Text(uiText("Find tabs"),color=c.text)
        }
        if (visible) {
            IconButton(onClick={ model.open(ChromePage.Bookmarks) }) {
                Icon(Icons.Default.Bookmarks,uiText("All bookmarks"),tint=c.icon)
            }
            LazyRow(Modifier.weight(1f)) {
                items(model.library.bookmarks,key={it.id}) { item ->
                    Box(Modifier.widthIn(max=180.dp).heightIn(min=48.dp)
                        .clickable { model.openUrl(item.url) }.padding(horizontal=10.dp),
                        contentAlignment=Alignment.CenterStart) {
                        Text(item.title.ifBlank { item.url },color=c.text,style=Design.Font.bodySmall,
                            maxLines=1,overflow=TextOverflow.Ellipsis)
                    }
                }
            }
        }
    }
}
