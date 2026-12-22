package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.comparePageChecks(app: Application, ui: (() -> Unit) -> Unit) {
    UserSettings(app).apply {
        startup = "dashboard"
        privateSession = false
        gribbleByDefault = false
    }
    val activity = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    fun await(condition: () -> Boolean) {
        repeat(200) {
            var ok = false
            ui { ok = condition() }
            if (ok) return
            SystemClock.sleep(125)
        }
        ui { error("Timeout ${model.tabs} ${model.engine.nativeTab?.problem}") }
    }
    val url = "https://example.com/?compare=1#page"
    try {
        ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
        await { model.tabs.isNotEmpty() }
        var original = 0
        var stack = 0
        ui {
            check(model.comparablePage == null)
            model.newTab(url)
            original = model.activeTabId
            stack = model.moveTabToNewStack(original)
            check(stack != 0)
        }
        await { model.comparablePage?.url == url && !model.isLoading }
        ui {
            model.updatePrivateSession(true)
            model.showMenu = true
        }
        findVisible("Open page in Gribble",true)
        await { model.engine.nativeTab != null && model.activeTab?.title == "Example Domain" && !model.isLoading }
        ui {
            val page = checkNotNull(model.comparablePage)
            check(page.native && page.isPrivate && page.stackId == stack && page.url == url)
            check(model.engine.webViewForTab(page.id) == null)
            model.updatePrivateSession(false)
            model.showMenu = true
        }
        findVisible("Open page in WebView")
        SystemClock.sleep(450)
        val image = requireNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("compare-menu.png").outputStream().use {
                image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { image.recycle() }
        findVisible("Open page in WebView",true)
        await { model.activeTab?.native == false && model.comparablePage?.url == url }
        ui {
            val page = checkNotNull(model.activeTab)
            check(page.id != original && page.isPrivate && page.stackId == stack)
            check(model.engine.webViewForTab(page.id) != null && !model.gribbleDefault)
            check(model.tabs.any { it.id == original && it.url == url && !it.isPrivate })
            model.newTab("about:blank")
            check(model.comparablePage == null)
            val count = model.tabs.size
            model.openInOtherEngine(page)
            check(model.tabs.size == count)
            check(nativeAddress("https://user:password@example.com/") == null)
        }
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
