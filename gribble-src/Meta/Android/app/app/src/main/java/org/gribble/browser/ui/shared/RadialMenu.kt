package org.gribble.browser.ui.shared

import androidx.activity.compose.BackHandler
import androidx.compose.animation.core.animateOffsetAsState
import androidx.compose.animation.core.spring
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.semantics.Role
import kotlin.math.*
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.UserSettings
import org.gribble.browser.design.Design
import org.gribble.browser.uiText

internal data class RadialAction(
    val icon: ImageVector,
    val label: String,
    val children: List<RadialAction> = emptyList(),
    val onClick: () -> Unit = {},
)

@Composable
internal fun RadialMenu(press: WebPress, pageActions: List<RadialAction>, prefs: UserSettings, selection: SelectionActions?, onDismiss: () -> Unit) {
    var expanded by remember(selection) { mutableStateOf<String?>(null) }
    val commands = buildList {
        if (selection != null) {
            val items = selection.entries().map { (title, perform) ->
                RadialAction(Icons.Filled.TextFields, title, onClick = perform)
            }
            if (items.isNotEmpty()) add(RadialAction(Icons.Filled.TextFields, "Selection", items))
        }
        addAll(pageActions)
    }
    val folder = commands.firstOrNull { it.label == expanded }
    val back: () -> Unit = { if (folder != null) expanded = null else onDismiss() }
    BackHandler(onBack = back)
    val chrome = Design.chrome()
    BoxWithConstraints(Modifier.fillMaxSize().background(Color.Black.copy(alpha = .23f))
        .pointerInput(Unit) { detectTapGestures(onTap = { onDismiss() }) }) {
        val density = LocalDensity.current
        val actions = folder?.children ?: commands
        val motion = remember(prefs.background) { !org.json.JSONObject(prefs.background).optBoolean("lowMotion") } && android.animation.ValueAnimator.areAnimatorsEnabled()
        // Platform actions can have arbitrary, localized labels and identical glyphs.
        val platformActions = selection != null && folder?.label == "Selection"
        val labeled = (prefs.radialLabels || platformActions) && density.fontScale <= 1.4f
        val diameter = prefs.radius.toFloat()
        val anchor = webCenter(press.origin / density.density, maxWidth.value, maxHeight.value)
        val center = anchor * density.density
        val reverse = prefs.radialReverse
        val captions = remember(actions.size,maxWidth,maxHeight,diameter,labeled,anchor,reverse) {
            if (labeled) webOffsets(actions.size,maxWidth.value,maxHeight.value,diameter,true,anchor,reverse) else null
        }
        val offsets = remember(actions.size,maxWidth,maxHeight,diameter,captions,anchor,reverse) {
            captions ?: webOffsets(actions.size,maxWidth.value,maxHeight.value,diameter,false,anchor,reverse)
        }
        if (offsets == null || platformActions && (captions == null || actions.any { it.label.length > 10 })) {
            Column(Modifier.align(Alignment.Center).widthIn(max = 320.dp)
                .heightIn(max = maxHeight).background(chrome.toolbar).verticalScroll(rememberScrollState())) {
                Text(uiText("Back"), Modifier.fillMaxWidth().clickable(onClick = back).padding(14.dp), color = chrome.accent)
                (folder?.children ?: commands).forEach { action ->
                    Row(Modifier.fillMaxWidth().clickable {
                        if (action.children.isNotEmpty()) expanded = action.label
                        else { action.onClick(); onDismiss() }
                    }.padding(12.dp)) {
                        Icon(action.icon, null, tint = chrome.accent)
                        Text(uiText(action.label), Modifier.padding(start = 10.dp), color = chrome.text)
                    }
                }
            }
            return@BoxWithConstraints
        }
        val cell = if (captions != null) 84.dp else 48.dp
        val itemHeight = if (captions != null) 70.dp else 48.dp
        val hub = actions.size
        val nodes = actions + RadialAction(Icons.Filled.Close,if (folder == null) "Dismiss menu" else "Back",onClick=back)
        fun activate(index: Int) {
            val action = nodes[index]
            when {
                index == hub -> back()
                action.children.isNotEmpty() -> expanded = action.label
                else -> { action.onClick(); onDismiss() }
            }
        }
        var touch by remember(expanded) { mutableStateOf<Offset?>(null) }
        val pointer = touch ?: press.pointer
        val delta = (pointer ?: center) - center
        val gaze = if (motion) delta * (2.5f/maxOf(1f,delta.getDistance())) else Offset.Zero
        val finger = pointer?.let { it / density.density - anchor }
        // Pull the closest spoke toward the finger and let its neighbors
        // yield. Pulling both equally would merge adjacent hit targets.
        val closest = if (motion && finger != null && finger.getDistance() > 24f)
            actions.indices.minByOrNull { (offsets[it] - finger).getDistance() } else null
        val positions = mutableListOf<State<Offset>>()
        nodes.forEachIndexed { index, action ->
            key(expanded,index,action.label) {
                var enter by remember(motion) { mutableStateOf(!motion || index == hub) }
                LaunchedEffect(motion) {
                    if (!enter) kotlinx.coroutines.delay((index % 7) * 9L)
                    enter = true
                }
                val rest = anchor + offsets[index]
                val pull = if (closest != null && finger != null && index != hub)
                    webPull(finger - offsets[index]) * (if (index == closest) 1f else -.45f) else Offset.Zero
                val target = if (index == hub) center else Offset(
                    (rest.x + pull.x).coerceIn(cell.value/2,maxWidth.value-cell.value/2),
                    (rest.y + pull.y).coerceIn(24f,maxHeight.value-itemHeight.value+24)
                ) * density.density
                positions.add(animateOffsetAsState(if (enter) target else center,
                    if (motion) spring(.59f, 610f + index % 4 * 32f) else androidx.compose.animation.core.snap(),label="Web spoke"))
            }
        }
        fun hit(point: Offset): Int? {
            val dp = density.density
            if ((point-center).getDistance() <= 24f*dp) return null
            return actions.indices.minByOrNull { (positions[it].value-point).getDistance() }?.takeIf {
                (positions[it].value-point).getDistance() <= 27f*dp &&
                    (positions[it].value-center).getDistance() >= 40f*dp
            }
        }
        val pressed = pointer?.let { hit(it) } ?: -1
        LaunchedEffect(press.release) {
            val up = press.release ?: return@LaunchedEffect
            press.release = null
            // A stationary lift leaves the menu available for ordinary taps.
            if ((up-press.origin).getDistance() > 28f*density.density) hit(up)?.let { activate(it) }
        }
        val onDrop by rememberUpdatedState<(Offset) -> Unit> { point -> hit(point)?.let { activate(it) } }
        Box(Modifier.fillMaxSize().pointerInput(expanded,actions.size) {
            awaitEachGesture {
                val down = awaitFirstDown(requireUnconsumed = false, pass = PointerEventPass.Initial)
                var dragging = false
                touch = down.position
                try {
                    while (true) {
                        val event = awaitPointerEvent(PointerEventPass.Initial)
                        val change = event.changes.singleOrNull() ?: break
                        if (change.id != down.id || change.isConsumed) break
                        if ((change.position-down.position).getDistance() > viewConfiguration.touchSlop) dragging = true
                        if (dragging) change.consume()
                        if (!change.pressed) {
                            if (dragging) onDrop(change.position)
                            break
                        }
                        touch = change.position
                    }
                } finally {
                    touch = null
                }
            }
        }) {
            Canvas(Modifier.fillMaxSize()) {
                positions.dropLast(1).forEach {
                    drawLine(chrome.muted.copy(alpha=.56f), center, it.value, .8.dp.toPx())
                }
            }
            if (captions == null && pressed in actions.indices) {
                Text(uiText(actions[pressed].label),Modifier.align(Alignment.TopCenter)
                    .padding(6.dp).background(chrome.toolbar,CircleShape).padding(horizontal=12.dp,vertical=4.dp),
                    color=chrome.text, maxLines=1,overflow=TextOverflow.Ellipsis)
            }
            nodes.forEachIndexed { index, action ->
                val branch = action.children.isNotEmpty()
                val accent = Design.Brand.stackColor(index + 1)
                val title = uiText(action.label)
                val caption = captions != null && index != hub
                Column(Modifier.offset {
                    val p = positions[index].value
                    IntOffset((p.x - (if (caption) cell else 48.dp).toPx()/2).roundToInt(), (p.y - 24.dp.toPx()).roundToInt())
                }.width(if (caption) cell else 48.dp).height(if (caption) itemHeight else 48.dp).clip(if (caption) androidx.compose.foundation.shape.RoundedCornerShape(14.dp) else CircleShape)
                    .clickable(role=Role.Button, onClickLabel=title) {
                        activate(index)
                    }, horizontalAlignment = Alignment.CenterHorizontally) {
                    Box(Modifier.size(if (pressed == index) 48.dp else 46.dp).shadow(2.dp,CircleShape).background(chrome.toolbar,CircleShape)
                        .border(1.dp,if (pressed == index) accent else chrome.separator,CircleShape),contentAlignment=Alignment.Center) {
                        Canvas(Modifier.fillMaxSize().padding(2.dp)) {
                            if (index == hub) Design.Brand.accents.forEachIndexed { part, color ->
                                drawArc(color, -90f + part * 72f, 68f, false, style = Stroke(1.6.dp.toPx()))
                            } else drawArc(accent,-152f,124f,false,style=Stroke(1.8.dp.toPx()))
                        }
                        if (index == hub) RadialBuddy(Modifier.size(41.dp).semantics { contentDescription = title },
                            chrome.toolbar,gaze,motion)
                        else Icon(action.icon,title,Modifier.size(22.dp),tint=chrome.text)
                        if (branch) Icon(Icons.Filled.ChevronRight,null,Modifier.align(Alignment.BottomEnd).padding(3.dp)
                            .size(13.dp).background(accent,CircleShape),tint=Color(0xff191b21))
                    }
                    if (caption) Text(title,Modifier.background(chrome.toolbar,CircleShape).padding(horizontal=4.dp),
                        style=Design.Font.caption,color=chrome.text,maxLines=1,overflow=TextOverflow.Ellipsis)
                }
            }
        }
    }
}
