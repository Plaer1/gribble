package org.gribble.browser

import android.app.Instrumentation
import android.graphics.Bitmap
import android.os.SystemClock
import android.view.MotionEvent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.GribbleEngineBox.Tab
import org.gribble.browser.engine.GribbleEngineBox.Stack
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.gribble.browser.ui.shared.*

internal fun stripChecks() {
    check(stripWidths(604f,2,null,false,false,60)==(300f to 300f))
    check(stripWidths(300f,100,null,false,false,60)==(16f to 60f))
    check(stripWidths(300f,100,null,true,false,60,true)==(32f to 60f))
    check(stripWidths(300f,11,72,true,false,60)==(24f to 60f))
    check(stripWidths(400f,4,null,false,true,60)==(184f to 184f))
    check(stripWidths(400f,4,null,false,false,60)==(97f to 97f))
    check(stripWidths(604f,2,null,false,false,400)==(200f to 400f))
    check(stripWidths(604f,2,184,false,false,400)==(184f to 184f))
    check(stripWidths(160f,1,null,false,true,480)==(160f to 160f))
    fun tab(id: Int, stack: Int) = Tab(id,"Tab $id","",false,false,false,false,stack)
    val pages = listOf(tab(2,1),tab(1,1),tab(3,0))
    val group = Stack(1,"First",2,true,2)
    val levels = stripRows(listOf(group),pages,1,"two-level")
    check(levels.primary.map { it.key } == listOf("group-1","page-3"))
    check(levels.secondary.map { it.tab.id } == listOf(2,1))
    check(stripRows(listOf(group),pages,3,"two-level").secondary.isEmpty())
    val compact = stripRows(listOf(group.copy(collapsed=false)),pages,1,"compact")
    check(compact.primary.map { it.key } == listOf("group-1","page-3") && compact.secondary.isEmpty())
    check((compact.primary.first() as StripEntry.Group).members == pages.take(2))
    check(stripRows(listOf(group),pages,1,"accordion").primary.map { it.key } == listOf("group-1","page-1","page-3"))
    check(stripRows(listOf(group),pages,3,"accordion").primary.map { it.key } == listOf("group-1","page-3"))
    check(stripRows(listOf(group.copy(collapsed=false)),pages,3,"accordion").primary.map { it.key } ==
        listOf("group-1","page-2","page-1","page-3"))
}

internal fun Instrumentation.stripDeviceChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    val wide = activity.resources.configuration.screenWidthDp>=834
    lateinit var model: BrowserModel
    val ids = mutableListOf<Int>()
    fun position(value: String) = ui {
        if (wide) model.settings.wideTabs=value else model.settings.phoneTabs=value
    }
    fun capture(name: String) {
        waitForIdleSync()
        Thread.sleep(650)
        val bitmap = requireNotNull(uiAutomation.takeScreenshot())
        activity.cacheDir.resolve("strip-$name.png").outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG,100,it) }
        bitmap.recycle()
    }
    // Accessibility updates can arrive after the new layout has been drawn.
    fun verifyPosition(name: String, matches: (android.graphics.Rect,android.graphics.Rect) -> Boolean) {
        var observed = ""
        repeat(25) {
            val tab=findVisible("Tab: Recipes")
            val address=findVisible("Address and search")
            if (matches(tab,address)) return
            observed = "tab=$tab address=$address"
            Thread.sleep(150)
        }
        error("Tab placement failed for $name ($observed)")
    }
    fun doubleTap() {
        val rect=findVisible("Tab: Recipes")
        repeat(2) {
            val down=SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
                val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,
                    rect.left+rect.width()*.30f,rect.exactCenterY(),0)
                try { sendPointerSync(event) } finally { event.recycle() }
            }
            Thread.sleep(65)
        }
    }
    try {
        stripChecks()
        ui {
            model=ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.apply {
                doubleTapTab="rename"
                inlineTabAddress=false
                phoneTabs="sheet"
                wideTabs="left"
                tabPosition="last"
                closeButtons="selected-or-hover"
                confirmTabs=false
                activeToPrevious=false
                limitTabWidth=true
                maximumTabWidth="172"
                horizontalAlignment="center"
            }
            model.open(ChromePage.Settings)
        }
        findVisible("Tabs and startup",true)
        findVisible("Jump to section",true)
        findVisible("Tab strip",true)
        findVisible(if (wide) "Wide screen tab bar" else "Phone tab bar",true)
        findVisible("Top",true)
        findVisible("Horizontal tab alignment")
        val saved=UserSettings(activity)
        check(if (wide) saved.wideTabs=="top" && saved.phoneTabs=="sheet" else saved.phoneTabs=="top" && saved.wideTabs=="left")
        ui {
            model.closePage()
            for (name in listOf("Reading","Maps","Notes","Sketches","Recipes")) {
                model.newTab("",false)
                ids.add(model.activeTabId)
                check(model.engine.loadLocalHtml("<title>$name</title><body>$name</body>",model.activeTabId))
            }
        }
        verifyPosition("top") { tab,address -> tab.bottom <= address.top }
        capture(if (wide) "wide-top" else "top")
        ui { model.selectTab(ids.first()) }
        findVisible("Tab: Reading")
        unreadChecks(model,ids.first(),ids[1],ui,::capture)
        findVisible("Tab: Maps",true)
        findVisible("Close tab Maps",true)
        waitForIdleSync()
        ui {
            check(model.tabs.none { it.id==ids[1] })
            model.selectTab(ids.last())
        }
        stackModeChecks(activity,model,ids,ui,::capture)
        stackDragChecks(activity,model,ids,ui,::capture)
        stripRevealChecks(activity,model,ids,ui,::capture)
        previewChecks(activity,model,ids,ui,::capture)
        tileChecks(activity,model,ids,ui,::capture)
        position("bottom")
        capture(if (wide) "wide-bottom" else "bottom")
        verifyPosition("bottom") { tab,address ->
            tab.bottom <= address.top && tab.top > activity.window.decorView.height / 2
        }
        if (wide) {
            position("unified")
            capture("unified")
            verifyPosition("unified") { tab,address -> address.bottom <= tab.top && address.left < tab.right }
            position("right")
            capture("right")
            verifyPosition("right") { tab,address -> tab.left > address.right }
            position("left")
            capture("left")
            verifyPosition("left") { tab,address -> tab.right < address.left }
            railPreviewChecks(activity,model,ids,ui,::capture)
            tileChecks(activity,model,ids,ui,::capture,rail=true)
        } else {
            doubleTap()
            findVisible("Rename tab")
            findVisible("Cancel",true)
            ui { model.settings.inlineTabAddress=true }
            waitForIdleSync()
            Thread.sleep(500)
            doubleTap()
            findVisible("Edit tab address")
            capture("address")
            findVisible("Cancel tab address",true)
            waitForIdleSync()
            ui { check(model.tabControls.editingAddress==null) }
            Thread.sleep(500)
            doubleTap()
            findVisible("Edit tab address")
            waitForIdleSync()
            Thread.sleep(450)
            sendStringSync("@history recipes")
            sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_ENTER)
            findVisible("History")
            ui {
                check(model.openPage==ChromePage.History && model.localQuery=="recipes")
                model.closePage()
            }
            position("sheet")
            findVisible("Tabs",true)
            findVisible("Tab: Recipes")
            for (command in listOf("Tile beside","Tile below")) {
                findVisible("Tab menu for Reading",true)
                findVisible(command)
                if (command=="Tile beside") capture("tile-menu")
                findVisible(command,true)
                waitForIdleSync()
                ui {
                    check(!model.showTabsSheet && model.tiledIds==listOf(ids.last(),ids.first()))
                    check((model.tiles as org.gribble.browser.model.Tile.Pairing).vertical==(command=="Tile below"))
                    model.closeSplit()
                }
                if (command=="Tile beside") findVisible("Tabs",true)
            }
        }
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
