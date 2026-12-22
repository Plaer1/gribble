package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.layout.onPlaced
import androidx.compose.ui.layout.positionInParent
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import kotlin.math.roundToInt

@Composable
internal fun Section(title: String, body: @Composable ColumnScope.() -> Unit) {
    val c = Design.chrome()
    val destination = LocalDestination.current?.takeIf { it.title == title }
    var offset by remember(destination) { mutableIntStateOf(-1) }
    if (destination != null && offset >= 0) LaunchedEffect(destination) {
        if (!destination.positioned) {
            destination.scroll.scrollTo(offset)
            destination.positioned = true
        }
    }
    val anchor = if (destination == null) Modifier else Modifier.onPlaced {
        if (offset < 0) offset = it.positionInParent().y.roundToInt().coerceAtLeast(0)
    }
    Column(anchor.fillMaxWidth().background(c.toolbar.copy(alpha = .96f), RoundedCornerShape(Design.corner(16.dp))).padding(Design.spacing(16.dp)),
        verticalArrangement = Arrangement.spacedBy(Design.spacing(12.dp))) {
        Text(sectionTitle(title), modifier = Modifier.fillMaxWidth(), style = Design.Font.comic(19, FontWeight.Bold), color = if (destination != null) c.accent else c.text)
        body()
    }
}

@Composable
internal fun Note(text: String) = Text(text, color = Design.chrome().muted, style = Design.Font.bodySmall)

@Composable
internal fun Toggle(label: String, checked: Boolean, hint: String = "", change: (Boolean) -> Unit) {
    val c = Design.chrome()
    Row(Modifier.fillMaxWidth().heightIn(min = 48.dp).toggleable(checked,role = Role.Switch,onValueChange = change),
        verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f).padding(end = 12.dp)) {
            Text(label, style = Design.Font.body, color = c.text)
            if (hint.isNotBlank()) Note(hint)
        }
        Switch(checked, null)
    }
}

@Composable
internal fun Choice(label: String, value: String, options: Map<String,String>, change: (String) -> Unit) {
    var open by remember { mutableStateOf(false) }
    val c = Design.chrome()
    Box {
        Row(Modifier.fillMaxWidth().heightIn(min = 48.dp).clickable { open = true },
            verticalAlignment = Alignment.CenterVertically) {
            Text(label, style = Design.Font.body, color = c.text, modifier = Modifier.weight(1f))
            Text((options[value] ?: value) + "  ▾", style = Design.Font.bodySmall, color = c.accent,
                modifier = Modifier.weight(1f,fill=false))
        }
        DropdownMenu(expanded = open, onDismissRequest = { open = false }, containerColor = c.toolbar) {
            options.forEach { (key,title) ->
                DropdownMenuItem(text = { Text(if (value == key) "✓  $title" else title,style=Design.Font.body,color=c.text) },
                    onClick = { open = false; change(key) })
            }
        }
    }
}

@Composable
internal fun Range(label: String, value: Double, min: Double, max: Double, step: Double = 1.0,
                   unit: String = "", default: Double? = null, whole: Boolean = false, change: (Double) -> Unit) {
    var draft by remember(value,label) { mutableDoubleStateOf(value) }
    Column {
        Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
            Text(label,style = Design.Font.body, color = Design.chrome().text, modifier = Modifier.weight(1f))
            if (default == null) Text("%.2f".format(java.util.Locale.ROOT,draft).trimEnd('0').trimEnd('.') + unit, color = Design.chrome().accent)
        }
        Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
            Slider(draft.toFloat(), onValueChange = {
                val ticks = ((it-min)/step).roundToInt()
                draft = (min + if (step == 0.1) ticks / 10.0 else ticks * step).coerceIn(min,max)
            }, modifier=Modifier.weight(1f),valueRange=min.toFloat()..max.toFloat(),onValueChangeFinished={ change(draft) })
            if (default != null) DarkNumber(label,draft,min,max,unit,default,whole,change)
        }
    }
}

@Composable
internal fun Field(label: String, value: String, multi: Boolean = false, change: (String) -> Unit) {
    OutlinedTextField(value, change, Modifier.fillMaxWidth(), label = { Text(label) },
        singleLine = !multi, minLines = if (multi) 3 else 1, maxLines = if (multi) 8 else 1)
}

@Composable
internal fun Editor(label: String, value: String, multi: Boolean = false, save: (String) -> Unit) {
    var draft by remember(label,value) { mutableStateOf(value) }
    Field(label, draft, multi) { draft = it }
    if (draft != value) Row {
        TextButton(onClick = { draft = value }) { Text(uiText("Cancel")) }
        Button(onClick = { save(draft) }) { Text(uiText("Apply")) }
    }
}

internal fun sectionTitle(title: String): String =
    if (title.endsWith(" controls")) uiText("%1 controls", uiText(title.removeSuffix(" controls")))
    else uiText(title)
