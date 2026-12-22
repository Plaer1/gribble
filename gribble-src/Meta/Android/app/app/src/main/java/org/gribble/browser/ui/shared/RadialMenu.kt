package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.filled.TextFields
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlin.math.cos
import kotlin.math.sin
import org.gribble.browser.design.Design

data class RadialAction(val icon: ImageVector, val label: String, val onClick: () -> Unit)

@Composable
internal fun RadialMenu(origin: Offset, pageActions: List<RadialAction>, prefs: org.gribble.browser.data.UserSettings, selection: SelectionActions?, onDismiss: () -> Unit) {
    var expanded by remember(selection) { mutableStateOf(false) }
    val actions = if (selection == null) pageActions else
        listOf(RadialAction(Icons.Filled.TextFields, "Selection") { expanded = true }) + pageActions
    val back = { if (expanded) expanded = false else onDismiss() }
    BackHandler(onBack = back)
    val chrome = Design.chrome()
    BoxWithConstraints(Modifier.fillMaxSize().background(Color.Black.copy(alpha = .32f))
        .pointerInput(Unit) { detectTapGestures(onTap = { onDismiss() }) }) {
        if (expanded && selection != null) {
            Column(Modifier.align(Alignment.Center).widthIn(max = 320.dp)
                .heightIn(max = maxHeight).background(chrome.toolbar).verticalScroll(rememberScrollState())) {
                Text(uiText("Back"), Modifier.fillMaxWidth().clickable(onClick = back).padding(14.dp), color = chrome.accent)
                selection.entries().forEach { (label, perform) ->
                    Text(label, Modifier.fillMaxWidth().clickable {
                        perform()
                        onDismiss()
                    }.padding(14.dp), color = chrome.text)
                }
            }
            return@BoxWithConstraints
        }
        val diameter = minOf(prefs.radius.toInt().dp, maxWidth, maxHeight)
        val spacing = sin(Math.PI / maxOf(2, actions.size)).toFloat()
        val button = minOf(66.dp, diameter / 3.5f, (diameter - 8.dp) * (spacing / (1f + spacing)))
        val density = LocalDensity.current
        val radius = with(density) { (diameter / 2 - button / 2 - 4.dp).toPx() }
        val size = with(density) { diameter.roundToPx() }
        val x = (origin.x.toInt() - size / 2).coerceIn(0, constraints.maxWidth - size)
        val y = (origin.y.toInt() - size / 2).coerceIn(0, constraints.maxHeight - size)
        Box(Modifier.offset { IntOffset(x, y) }.size(diameter).clip(CircleShape)
            .background(chrome.toolbar), contentAlignment = Alignment.Center) {
            actions.forEachIndexed { index, action ->
                val angle = -Math.PI / 2 + (if (prefs.radialReverse) -2 else 2) * Math.PI * index / actions.size
                Column(Modifier.offset { IntOffset((cos(angle)*radius).toInt(), (sin(angle)*radius).toInt()) }
                    .size(button).clip(CircleShape).background(chrome.field)
                    .clickable { if (selection == null || index != 0) onDismiss(); action.onClick() },
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.Center) {
                    Icon(action.icon, if (!prefs.radialLabels || button < 58.dp) uiText(action.label) else null, tint = chrome.accent)
                    if (prefs.radialLabels && button >= 58.dp) Text(uiText(action.label), style = Design.Font.caption, color = chrome.text, maxLines = 1)
                }
            }
            Box(Modifier.size(button).clip(CircleShape).background(Design.Brand.gold)
                .clickable(onClick = onDismiss), contentAlignment = Alignment.Center) {
                Icon(Icons.Filled.Close, uiText("Dismiss menu"), tint = Color.Black)
            }
        }
    }
}
