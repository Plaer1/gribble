package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.input.key.*
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

@Composable
fun FindBar(model: BrowserModel, modifier: Modifier = Modifier) {
    val chrome = Design.chrome()
    val find = model.pageFind
    val hint = stringResource(R.string.find_hint)
    val focus = remember { FocusRequester() }
    LaunchedEffect(Unit) { focus.requestFocus() }
    val label = when (val n = find.count) {
        null -> if (find.query.isEmpty()) "" else uiText("Searching…")
        -1 -> uiText("Search unavailable")
        0 -> uiText("No matches")
        else -> uiText("%1 of %2", find.index + 1, n)
    }
    Row(modifier.fillMaxWidth().background(chrome.toolbar).padding(start = 10.dp, end = 4.dp, top = 4.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically) {
        BasicTextField(
            value = find.query, onValueChange = find::edit, singleLine = true,
            cursorBrush = SolidColor(chrome.accent), textStyle = Design.Font.body.copy(color = chrome.text),
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
            keyboardActions = KeyboardActions(onSearch = { find.move(true) }),
            modifier = Modifier.weight(1f).focusRequester(focus)
                .semantics { contentDescription = hint }
                .onPreviewKeyEvent {
                    if (it.key != Key.Enter && it.key != Key.NumPadEnter) false else {
                        if (it.type == KeyEventType.KeyDown) find.move(!it.isShiftPressed)
                        true
                    }
                },
            decorationBox = { inner ->
                Column(Modifier.fillMaxWidth().heightIn(min = 48.dp).background(chrome.root, RoundedCornerShape(12.dp))
                    .padding(horizontal = 12.dp, vertical = 4.dp), verticalArrangement = Arrangement.Center) {
                    Box {
                        if (find.query.isEmpty()) Text(hint,color = chrome.muted,style = Design.Font.body,maxLines = 1)
                        inner()
                    }
                    if (label.isNotEmpty()) Text(label,style = MaterialTheme.typography.labelSmall,
                        color = if (find.count == 0) MaterialTheme.colorScheme.error else chrome.accent,
                        maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite })
                }
            })
        if (model.activeTab?.native == true) IconToggleButton(checked = find.matchCase, onCheckedChange = { find.toggleCase() },
            modifier = Modifier.semantics { contentDescription = uiText("Match case") }) {
            Text(uiText("Aa"), color = if (find.matchCase) chrome.page else chrome.icon,
                modifier = Modifier.background(if (find.matchCase) chrome.accent else chrome.toolbar, RoundedCornerShape(8.dp))
                    .padding(6.dp))
        }
        for (next in listOf(false,true)) IconButton(onClick = { find.move(next) },enabled = find.canMove) {
            Icon(if (next) Icons.Filled.KeyboardArrowDown else Icons.Filled.KeyboardArrowUp,
                stringResource(if (next) R.string.find_next else R.string.find_previous),
                tint = if (find.canMove) chrome.icon else chrome.muted.copy(alpha = 0.45f))
        }
        IconButton(onClick = model::endFind) {
            Icon(Icons.Filled.Close,stringResource(R.string.find_close),tint = chrome.icon)
        }
    }
}
