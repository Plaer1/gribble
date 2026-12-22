package org.gribble.browser

import android.app.Instrumentation
import android.graphics.Rect
import android.os.SystemClock
import android.view.MotionEvent
import androidx.compose.ui.geometry.Offset
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.Tile
import org.gribble.browser.ui.shared.TileGeometry
import org.gribble.browser.ui.shared.verticalDrop

internal fun Instrumentation.tileChecks(activity: MainActivity, model: BrowserModel, ids: List<Int>,
        ui: (() -> Unit) -> Unit, capture: (String) -> Unit, rail: Boolean=false) {
    val portrait=androidx.compose.ui.geometry.Rect(0f,0f,400f,700f)
    check(verticalDrop(portrait,Offset(200f,350f)))
    check(!verticalDrop(portrait,Offset(20f,350f)))
    val landscape=androidx.compose.ui.geometry.Rect(0f,0f,700f,400f)
    check(!verticalDrop(landscape,Offset(350f,200f)))
    check(verticalDrop(landscape,Offset(350f,20f)))
    val tree=Tile.Page(1).split(1,2,false).split(2,3,true)
    check(tree.retain(setOf(1,3))?.ids==listOf(1,3))
    check(TileGeometry(tree,800,500,8,120).pages[3]?.top==254)
    val active=ids.last()
    val other=ids[3]
    val third=ids[2]
    val density=activity.resources.displayMetrics.density
    fun bounds(id:Int): Rect {
        val rect=Rect()
        ui {
            val view=requireNotNull(model.engine.webViewForTab(id))
            check(view.isShown)
            val xy=IntArray(2)
            view.getLocationOnScreen(xy)
            rect.set(xy[0],xy[1],xy[0]+view.width,xy[1]+view.height)
        }
        return rect
    }
    fun gesture(x:Float,y:Float,toX:Float,toY:Float,cancel:Boolean=false,shot:String?=null) {
        val down=SystemClock.uptimeMillis()
        fun send(type:Int,f:Float) {
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),type,x+(toX-x)*f,y+(toY-y)*f,0)
            try { sendPointerSync(event) } finally { event.recycle() }
        }
        send(MotionEvent.ACTION_DOWN,0f)
        if (x!=toX || y!=toY) for (i in 1..10) {
            Thread.sleep(16)
            send(MotionEvent.ACTION_MOVE,i/10f)
        }
        if (shot!=null) capture(shot)
        send(if (cancel) MotionEvent.ACTION_CANCEL else MotionEvent.ACTION_UP,1f)
        waitForIdleSync()
        Thread.sleep(450)
    }
    fun drag(name:String,pane:Int,below:Boolean,cancel:Boolean=false,shot:String?=null) {
        waitForIdleSync()
        Thread.sleep(400)
        val rect=findVisible("Tab: $name")
        val dest=bounds(pane)
        gesture(rect.left+(if (rail) 22 else 18)*density,rect.exactCenterY(),
            dest.left+dest.width()*(if (below) .5f else .88f),dest.top+dest.height()*(if (below) .84f else .5f),cancel,shot)
    }
    val settings=model.settings
    ui {
        settings.tileTitles=true
        settings.dragTiles=false
        settings.dragStacks=true
        settings.closeButtons="never"
        settings.maximumTabWidth="100"
        check(model.tilePartner(other,active)==null)
        settings.dragTiles=true
        settings.dragStacks=false
        model.tabControls.pin(other,true)
        check(model.tilePartner(other,active)==null)
        model.tabControls.pin(other,false)
        check(model.tilePartner(active,active)!=null)
    }
    if (rail) {
        drag("Sketches",active,false)
        ui { check(model.tiledIds==listOf(active,other)) }
        capture("rail-tiles")
    } else {
        drag("Sketches",active,true,cancel=true)
        ui { check(model.tiles==null) }
        drag("Sketches",active,true,shot="tile-target")
        ui { check(model.tiledIds==listOf(active,other)) { "Expected split, got ${model.tiles}" } }
        check(bounds(active).bottom<bounds(other).top)
        val grip=findVisible("Resize rows")
        val before=bounds(active).height()
        gesture(grip.exactCenterX(),grip.exactCenterY(),grip.exactCenterX(),grip.exactCenterY()-45*density)
        check(bounds(active).height()<before) { "Divider did not move" }
        ui { settings.dragStacks=true }
        drag("Notes",other,false)
        ui { check(model.tiledIds==listOf(active,other,third)); check(model.tilePartner(other,active)==null) }
        check(bounds(other).right<bounds(third).left)
        val dest=bounds(third)
        gesture(dest.exactCenterX(),dest.exactCenterY(),dest.exactCenterX(),dest.exactCenterY())
        ui { check(model.activeTabId==third && model.tiledIds.size==3) }
        capture("tiles")
        findVisible("Remove pane: Notes",true)
        ui {
            check(model.tabs.any { it.id==third } && model.tiledIds==listOf(active,other))
            model.dropTile(third,other,false)
            model.selectTab(third)
            model.closeTab(third)
            check(model.activeTabId==active && model.tiledIds==listOf(active,other))
        }
    }
    sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK)
    waitForIdleSync()
    Thread.sleep(500)
    ui {
        check(model.tiles==null && model.tabs.any { it.id==other })
        settings.dragTiles=false
        settings.dragStacks=true
        settings.closeButtons="selected-or-hover"
        settings.maximumTabWidth="172"
        model.selectTab(active)
    }
}
