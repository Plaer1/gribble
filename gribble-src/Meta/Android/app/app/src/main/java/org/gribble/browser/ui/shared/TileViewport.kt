package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.*
import androidx.compose.foundation.gestures.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.runtime.*
import androidx.compose.material3.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.ui.text.style.TextOverflow
import org.gribble.browser.ui.FaviconTile
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.*
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.*
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.Tile
import kotlin.math.roundToInt

internal data class Divider(val path: String, val vertical: Boolean, val rect: IntRect,
                            val span: Int, val position: Int, val low: Int, val high: Int)

internal class TileGeometry(root: Tile, width: Int, height: Int, private val gap: Int, private val minimum: Int) {
    val pages=linkedMapOf<Int,IntRect>()
    val bars=mutableListOf<Divider>()

    init { place(root,"",IntRect(0,0,width,height)) }

    private fun minimumSize(tile: Tile, vertical: Boolean): Int = when (tile) {
        is Tile.Page -> minimum
        is Tile.Pairing -> {
            val a=minimumSize(tile.first,vertical)
            val b=minimumSize(tile.second,vertical)
            if (vertical==tile.vertical) a+b+gap else maxOf(a,b)
        }
    }

    private fun place(tile: Tile, path: String, rect: IntRect) {
        if (tile is Tile.Page) { pages[tile.id]=rect; return }
        tile as Tile.Pairing
        val vertical=tile.vertical
        val span=((if (vertical) rect.height else rect.width)-gap).coerceAtLeast(0)
        val a=minimumSize(tile.first,vertical)
        val b=minimumSize(tile.second,vertical)
        val low=if (a+b<=span) a else (span.toFloat()*a/(a+b)).roundToInt()
        val high=if (a+b<=span) span-b else low
        val position=(span*tile.ratio).roundToInt().coerceIn(low,high)
        val x=rect.left+position
        val y=rect.top+position
        val line=if (vertical) rect.copy(top=y,bottom=y+gap) else rect.copy(left=x,right=x+gap)
        bars.add(Divider(path,vertical,line,span,position,low,high))
        place(tile.first,path+"0",if (vertical) rect.copy(bottom=y) else rect.copy(right=x))
        place(tile.second,path+"1",if (vertical) rect.copy(top=y+gap) else rect.copy(left=x+gap))
    }
}

@Composable
private fun frame(rect: IntRect): Modifier = with(LocalDensity.current) {
    Modifier.absoluteOffset { IntOffset(rect.left,rect.top) }
        .requiredSize(rect.width.coerceAtLeast(1).toDp(),rect.height.coerceAtLeast(1).toDp())
}

@Composable
internal fun TileViewport(model: BrowserModel, active: Int) {
    val chrome=Design.chrome()
    val drop=LocalTabDrag.current.tiles
    val tree=model.tiles ?: Tile.Page(active)
    BoxWithConstraints(Modifier.fillMaxSize().background(chrome.strip)) {
        val geometry=TileGeometry(tree,constraints.maxWidth,constraints.maxHeight,
            with(LocalDensity.current) { 8.dp.roundToPx() },with(LocalDensity.current) { 119.dp.roundToPx() })
        // Key by tab, not tree path. Splitting a neighbor must not detach a running renderer.
        for ((id,rect) in geometry.pages) key(id) {
            val focus=if (tree is Tile.Pairing) Modifier.pointerInput(id) {
                awaitEachGesture {
                    awaitFirstDown(requireUnconsumed=false,pass=PointerEventPass.Initial)
                    if (model.activeTabId!=id) model.selectTab(id)
                }
            } else Modifier
            Box(frame(rect).then(drop.bounds(id))) {
                Column(Modifier.fillMaxSize()) {
                    if (tree is Tile.Pairing && model.settings.tileTitles) TileTitle(model,id)
                    Box(Modifier.weight(1f).fillMaxWidth().then(focus)) {
                        WebViewHost(model,id,Modifier.fillMaxSize())
                    }
                }
                if (tree is Tile.Pairing && id==active)
                    Box(Modifier.matchParentSize().border(2.dp,chrome.accent))
                with(drop) { highlight(id) }
            }
        }
        for (bar in geometry.bars) key(bar.path) { TileDivider(model,bar) }
    }
}

@Composable
private fun TileTitle(model: BrowserModel, id: Int) {
    val chrome=Design.chrome()
    val tab=model.tabs.firstOrNull { it.id==id } ?: return
    val title=if (tab.isPrivate) uiText("No history") else model.tabControls.display(tab).ifBlank { tab.url.ifBlank { uiText("New tab") } }
    Row(Modifier.fillMaxWidth().height(40.dp).background(chrome.toolbar),
        verticalAlignment=Alignment.CenterVertically) {
        Row(Modifier.weight(1f).fillMaxHeight().clickable { model.selectTab(id) }.padding(start=9.dp),
            verticalAlignment=Alignment.CenterVertically,horizontalArrangement=Arrangement.spacedBy(7.dp)) {
            FaviconTile("",title)
            Text(title,style=MaterialTheme.typography.labelMedium,color=chrome.text,maxLines=1,overflow=TextOverflow.Ellipsis)
        }
        IconButton(onClick={model.untile(id)},modifier=Modifier.size(40.dp)) {
            Icon(Icons.Default.Close,uiText("Remove pane: %1", title),Modifier.size(18.dp),tint=chrome.icon)
        }
    }
}

@Composable
private fun TileDivider(model: BrowserModel, bar: Divider) {
    val chrome=Design.chrome()
    val inset=with(LocalDensity.current) { 9.dp.roundToPx() }
    val hit=with(bar.rect) {
        if (bar.vertical) copy(top=top-inset,bottom=bottom+inset)
        else copy(left=left-inset,right=right+inset)
    }
    val current by rememberUpdatedState(bar)
    fun resize(position: Float) {
        val b=current
        if (b.span>0) model.resizeTile(b.path,position.coerceIn(b.low.toFloat(),b.high.toFloat())/b.span)
    }
    val gesture=Modifier.pointerInput(bar.vertical,bar.span) {
        var position=0f
        detectDragGestures(onDragStart={position=current.position.toFloat()}) { _,delta ->
            position+=if (bar.vertical) delta.y else delta.x
            resize(position)
        }
    }
    Box(frame(hit).then(gesture).semantics {
        contentDescription=if (bar.vertical) uiText("Resize rows") else uiText("Resize columns")
        customActions=listOf(
            CustomAccessibilityAction(uiText("Grow first pane")) { resize(bar.position+bar.span*.1f); true },
            CustomAccessibilityAction(uiText("Shrink first pane")) { resize(bar.position-bar.span*.1f); true },
            CustomAccessibilityAction(uiText("Equal sizes")) { resize(bar.span*.5f); true })
    },contentAlignment=Alignment.Center) {
        val grip=if (bar.vertical) Modifier.size(44.dp,4.dp) else Modifier.size(4.dp,44.dp)
        Box(grip.background(chrome.muted,CircleShape))
    }
}
