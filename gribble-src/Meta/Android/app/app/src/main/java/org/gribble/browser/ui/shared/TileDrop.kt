package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.layout.*
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import kotlin.math.min

internal val LocalTabDrag = staticCompositionLocalOf<StackDrag> { error("Missing tab drag host") }

// The desktop target chooses the closest normalized edge, or the longer axis in the center.
internal fun verticalDrop(rect: Rect, point: Offset): Boolean {
    val x=min(point.x-rect.left,rect.right-point.x)/rect.width
    val y=min(point.y-rect.top,rect.bottom-point.y)/rect.height
    return when {
        x<.22f && x<y -> false
        y<.22f && y<x -> true
        else -> rect.height>rect.width
    }
}

internal class TileDrop(private val model: BrowserModel) {
    private data class Target(val pane: Int, val partner: Int, val vertical: Boolean)
    private val panes=mutableMapOf<Int,LayoutCoordinates>()
    private var target by mutableStateOf<Target?>(null)

    private fun fits(rect: Rect, vertical: Boolean): Boolean {
        val density=model.getApplication<android.app.Application>().resources.displayMetrics.density
        return (if (vertical) rect.height else rect.width) >= 248*density
    }

    fun canPlace(source: Int, vertical: Boolean): Boolean {
        val pane=model.activeTabId
        val layout=panes[pane] ?: return false
        return source!=pane && layout.isAttached && fits(layout.boundsInRoot(),vertical) &&
            model.tilePartner(source,pane,drag=false)!=null
    }

    private fun locate(id: Int, point: Offset): Target? {
        if (!model.settings.dragTiles) return null
        for ((pane, layout) in panes) {
            if (!layout.isAttached) continue
            val rect=layout.boundsInRoot()
            if (point !in rect) continue
            val partner=model.tilePartner(id,pane) ?: return null
            val vertical=verticalDrop(rect,point)
            if (!fits(rect,vertical)) return null
            return Target(pane,partner,vertical)
        }
        return null
    }

    fun move(id: Int, point: Offset) { target=locate(id,point) }
    fun finish(id: Int, point: Offset, commit: Boolean) {
        val drop=target
        target=null
        if (commit && drop!=null && drop==locate(id,point)) model.dropTile(id,drop.pane,drop.vertical)
    }

    @Composable
    fun bounds(id: Int): Modifier {
        DisposableEffect(id) { onDispose { panes.remove(id) } }
        return Modifier.onGloballyPositioned { panes[id]=it }
    }

    @Composable
    fun BoxScope.highlight(id: Int) {
        val drop=target?.takeIf { it.pane==id } ?: return
        val chrome=Design.chrome()
        val placement=if (drop.vertical) Modifier.fillMaxWidth().fillMaxHeight(.5f).align(Alignment.BottomCenter)
            else Modifier.fillMaxHeight().fillMaxWidth(.5f).align(Alignment.CenterEnd)
        Box(placement.background(chrome.accent.copy(alpha=.22f)).border(2.dp,chrome.accent),
            contentAlignment=Alignment.Center) {
            Surface(shape=MaterialTheme.shapes.medium,color=chrome.toolbar,contentColor=chrome.text) {
                Text(if (drop.vertical) uiText("Tile below") else uiText("Tile beside"),Modifier.padding(12.dp))
            }
        }
    }
}
