package org.gribble.browser.ui.shared

import android.os.SystemClock
import androidx.compose.animation.core.*
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.*
import androidx.compose.ui.unit.dp
import org.gribble.browser.model.BrowserModel

// Shared by both rows. Use clipped bounds so a scrolled-off page cannot receive a drop.
internal class StackDrag(private val model: BrowserModel) {
    val tiles=TileDrop(model)
    private val bounds = mutableMapOf<StripEntry,LayoutCoordinates>()
    private var source by mutableIntStateOf(0)
    private var target by mutableStateOf<StripEntry?>(null)
    private var entered = 0L
    private var lastPoint = Offset.Zero
    private val delay get() = model.settings.stackDelay.toInt().coerceIn(100,2000)

    private fun accepts(id: Int, item: StripEntry): Boolean {
        val controls = model.tabControls
        if (!model.settings.dragStacks || id in controls.pins || controls.selection.isNotEmpty()) return false
        val origin = model.tabs.firstOrNull { it.id == id } ?: return false
        return when (item) {
            is StripEntry.Group -> origin.stackId != item.stack.id && model.stacks.any { it.id == item.stack.id }
            is StripEntry.Page -> item.tab.id != id && item.tab.id !in controls.pins &&
                model.tabs.any { it.id == item.tab.id && (it.stackId == 0 || it.stackId != origin.stackId) }
        }
    }

    private fun move(id: Int, point: Offset) {
        lastPoint = point
        source = id
        tiles.move(id,point)
        val next = bounds.entries.firstOrNull { (entry, layout) ->
            layout.isAttached && point in layout.boundsInRoot() && accepts(id,entry)
        }?.key
        if (next?.key != target?.key) entered = SystemClock.uptimeMillis()
        target = next
    }

    private fun finish(commit: Boolean) {
        val id = source
        val item = target
        source = 0
        target = null
        tiles.finish(id,lastPoint,commit)
        if (!commit || item == null || SystemClock.uptimeMillis()-entered < delay ||
            !accepts(id,item)) return
        val layout = bounds[item] ?: return
        if (!layout.isAttached || lastPoint !in layout.boundsInRoot()) return
        when (item) {
            is StripEntry.Group -> model.assignTabToStack(id,item.stack.id)
            is StripEntry.Page -> {
                val other = model.tabs.first { it.id == item.tab.id }
                if (other.stackId == 0) model.groupTabs(linkedSetOf(other.id,id))
                else model.assignTabToStack(id,other.stackId)
            }
        }
    }

    @Composable
    fun handle(id: Int, rail: Boolean=false): Modifier {
        if ((!model.settings.dragTiles && (rail || !model.settings.dragStacks)) || id in model.tabControls.pins || model.tabControls.selection.isNotEmpty())
            return Modifier
        var layout by remember { mutableStateOf<LayoutCoordinates?>(null) }
        DisposableEffect(id) { onDispose { if (source == id) finish(false) } }
        return Modifier.onGloballyPositioned { layout=it }.pointerInput(id) {
            detectDragGestures(onDragCancel={finish(false)},onDragEnd={finish(true)}) { change,_ ->
                layout?.takeIf { it.isAttached }?.let { move(id,it.localToRoot(change.position)) }
            }
        }
    }

    @Composable
    fun destination(item: StripEntry, accent: Color): Modifier {
        DisposableEffect(item) { onDispose { bounds.remove(item) } }
        val placement = Modifier.onGloballyPositioned { bounds[item]=it }
        val active = target?.key == item.key
        val dragging = item is StripEntry.Page && item.tab.id == source
        if (!active && !dragging) return placement
        val progress = remember(item.key) { Animatable(0f) }
        val duration = delay
        LaunchedEffect(active,duration) {
            if (active) progress.animateTo(1f,tween(duration,easing=LinearEasing))
        }
        return placement.drawWithContent {
            drawContent()
            val amount = progress.value
            val radius = CornerRadius(9.dp.toPx())
            drawRoundRect(accent.copy(alpha=if (dragging) .16f else .12f+.18f*amount),cornerRadius=radius)
            if (active) {
                drawRoundRect(accent.copy(alpha=if (amount>=1f) 1f else .45f),cornerRadius=radius,style=Stroke(4.dp.toPx()))
                val y = size.height-2.dp.toPx()
                drawLine(accent,Offset(radius.x,y),Offset(radius.x+(size.width-2*radius.x)*amount,y),3.dp.toPx())
            }
        }
    }
}
