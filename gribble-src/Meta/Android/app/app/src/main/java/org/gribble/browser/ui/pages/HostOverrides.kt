package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import org.gribble.browser.design.Design

/** The caller supplies either the regular or the temporary map, never a merged list. */
@Composable
internal fun <T> HostOverrides(
    category: String, temporary: Boolean, values: Map<String,T>,
    reset: (String) -> Unit, resetAll: () -> Unit,
    editor: @Composable (String,T) -> Unit
) {
    if (values.isEmpty()) return
    val title = if (temporary) uiText("Temporary %1 overrides", category) else uiText("%1 overrides", category)
    var open by remember(temporary) { mutableStateOf(false) }
    TextButton(onClick={ open=true }) { Text("$title (${values.size})") }
    if (!open) return
    key(temporary) {
        var query by remember { mutableStateOf("") }
        var confirming by remember(values) { mutableStateOf(false) }
        val results = remember(values,query) {
            values.keys.filter { it.contains(query.trim(),ignoreCase=true) }.sorted()
        }
        Dialog(onDismissRequest={ open=false }) {
            val chrome = Design.chrome()
            Surface(shape=MaterialTheme.shapes.extraLarge,color=chrome.toolbar,contentColor=chrome.text) {
                Column(Modifier.fillMaxWidth().padding(horizontal=18.dp,vertical=10.dp)) {
                    Text(title,style=Design.Font.comic(18),modifier=Modifier.padding(vertical=6.dp))
                    Field(uiText("Filter sites"),query) { query=it }
                    val list = rememberLazyListState()
                    LaunchedEffect(query) { list.scrollToItem(0) }
                    LazyColumn(Modifier.weight(1f,fill=false),state=list) {
                        if (results.isEmpty()) item { Text(uiText("No matching sites"),Modifier.padding(vertical=18.dp)) }
                        items(results,key={it}) { host ->
                            Text(host,Modifier.fillMaxWidth().padding(top=12.dp),style=Design.Font.body)
                            Row(verticalAlignment=Alignment.CenterVertically) {
                                Box(Modifier.weight(1f)) { editor(host,values.getValue(host)) }
                                TextButton(onClick={reset(host)},modifier=Modifier.semantics {
                                    contentDescription=uiText("Reset %1", host)
                                }) { Text(uiText("Reset")) }
                            }
                            HorizontalDivider(color=chrome.separator)
                        }
                    }
                    Row(Modifier.fillMaxWidth(),horizontalArrangement=Arrangement.SpaceBetween) {
                        TextButton(onClick={confirming=true}) { Text(uiText("Reset all (%1)", values.size)) }
                        TextButton(onClick={open=false}) { Text(uiText("Done")) }
                    }
                }
            }
        }
        if (confirming) AlertDialog(
            onDismissRequest={confirming=false},
            title={ Text(uiText("Reset all %1 overrides?", values.size)) },
            text={
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    Text(if (temporary) uiText("All no-history tabs will use your regular %1 settings. Saved choices stay unchanged.", category)
                         else uiText("Saved %1 overrides will be removed for every site. Temporary choices stay unchanged.", category))
                    if (results.size != values.size) Text(uiText("This includes sites hidden by the filter."))
                }
            },
            dismissButton={ TextButton(onClick={confirming=false}) { Text(uiText("Cancel")) } },
            confirmButton={ TextButton(onClick={confirming=false; open=false; resetAll()}) { Text(uiText("Reset all")) } }
        )
    }
}
