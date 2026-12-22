package org.gribble.browser

import android.app.Instrumentation
import android.graphics.Rect
import android.view.accessibility.AccessibilityNodeInfo
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage

internal fun Instrumentation.findVisible(label: String, click: Boolean=false, attempts: Int=50): Rect {
    val box = Rect()
    val automation = uiAutomation

    val labels=mutableSetOf<String>()
    fun visit(node: AccessibilityNodeInfo, parent: AccessibilityNodeInfo?): Boolean {
        val target = if (node.isClickable) node else parent
        val name = node.contentDescription?.toString() ?: node.text?.toString()
        if (node.isVisibleToUser && name!=null) {
            labels.add(name.take(48))
            if (name==label) {
                node.getBoundsInScreen(box)
                if (!box.isEmpty && (!click || target?.performAction(AccessibilityNodeInfo.ACTION_CLICK)==true)) return true
            }
        }
        for (i in 0 until node.childCount) {
            val child=node.getChild(i) ?: continue
            if (visit(child,target)) return true
        }
        return false
    }
    repeat(attempts) { attempt ->
        // A layout change can leave the accessibility cache one tab behind the drawn strip.
        if (attempt>0 && attempt%5==0 && android.os.Build.VERSION.SDK_INT>=33) automation.clearCache()
        val root=automation.rootInActiveWindow
        if (root!=null && visit(root,null)) return box
        Thread.sleep(200)
    }
    error("No visible settings entry for $label among ${labels.toList().takeLast(20)}")
}

/** Disposable phone only. Real Compose save/restore with the same activity ViewModel. */
internal fun Instrumentation.recreateSettings(first: MainActivity, ui: (() -> Unit) -> Unit) {
    var active = first
    try {
        ui { ViewModelProvider(first)[BrowserModel::class.java].showDarkSettings() }
        findVisible("Jump to section",true)
        findVisible("Automation",true)
        findVisible("Schedule")
        val monitor = addMonitor(MainActivity::class.java.name,null,false)
        try {
            ui { first.recreate() }
            active = requireNotNull(waitForMonitorWithTimeout(monitor,30000) as? MainActivity)
            check(active !== first)
        } finally { removeMonitor(monitor) }
        findVisible("Schedule")
        ui { active.onBackPressedDispatcher.onBackPressed() }
        findVisible("Recolor websites")
        ui {
            active.onBackPressedDispatcher.onBackPressed()
            check(ViewModelProvider(active)[BrowserModel::class.java].openPage==ChromePage.None)
        }
    } finally {
        ui { active.finish() }
        waitForIdleSync()
    }
}
