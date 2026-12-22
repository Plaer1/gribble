package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.view.WindowInsets
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.newTabFocusChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
    fun ime() = activity.window.decorView.rootWindowInsets?.isVisible(WindowInsets.Type.ime()) == true
    fun await(label: String, condition: () -> Boolean) {
        repeat(150) {
            var ready = false
            ui { ready = condition() }
            if (ready) return
            SystemClock.sleep(100)
        }
        ui { error("$label tab=${model.activeTab} editing=${model.isEditingAddress} ime=${ime()} focus=${activity.currentFocus} value=${model.addressValue}") }
    }
    fun capture(name: String) {
        SystemClock.sleep(1100)
        val image = requireNotNull(uiAutomation.takeScreenshot())
        try {
            activity.cacheDir.resolve("focus-$name.png").outputStream().use {
                image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { image.recycle() }
    }
    await("startup") { model.activeTab != null }
    ui {
        check(!model.isEditingAddress)
        model.settings.focusPageOnNewTab = false
        model.settings.gribbleByDefault = false
        model.settings.newTabMode = "blank"
    }
    findVisible("New tab",true)
    await("address") { model.isEditingAddress && model.addressFieldText == "about:blank" && ime() }
    capture("address")
    sendStringSync("abc")
    await("replacement") { model.addressFieldText == "abc" && model.typedAddress }
    ui {
        model.settings.focusPageOnNewTab = true
        model.settings.newTabMode = "dashboard"
        model.newPrivateTab()
    }
    await("dashboard") { model.activeTab?.isPrivate == true && !model.isEditingAddress && !ime() }
    capture("dashboard")
    ui {
        model.settings.newTabMode = "blank"
        model.newTab(gribble=false)
    }
    await("webview") { model.engine.webViewForTab(model.activeTabId)?.hasFocus() == true && !ime() }
    ui { model.newTab(gribble=true) }
    await("gribble") { model.engine.nativeTab?.surface?.hasFocus() == true && !ime() }
    ui {
        model.settings.focusPageOnNewTab = false
        model.newTab(gribble=true)
    }
    await("gribble address") { model.isEditingAddress && model.engine.nativeTab?.surface != null && ime() }
    sendStringSync("def")
    await("gribble replacement") { model.addressFieldText == "def" }
    ui {
        val id = model.tabs.first().id
        model.newTab()
        model.selectTab(id)
        check(model.newTabFocus == null)
    }
    await("switch away") { !model.isEditingAddress && !ime() }
    ui {
        activity.finish()
    }
}
