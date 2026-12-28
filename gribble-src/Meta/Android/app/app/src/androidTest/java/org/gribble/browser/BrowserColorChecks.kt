package org.gribble.browser

import android.app.Instrumentation
import android.content.Context
import android.graphics.Bitmap
import androidx.compose.ui.graphics.toArgb
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.design.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.gribble.browser.ui.pages.searchableSections
import org.gribble.browser.ui.pages.ranked

internal fun colorChecks(context: Context) {
    for (dark in listOf(true,false)) {
        val catalog = BrowserColors(context,dark)
        check(catalog.themes.size == 17)
        val links = searchableSections(emptyList(),false)
        for (theme in catalog.themes) {
            check(links.ranked(theme.label).any { it.title == "Browser theme" })
            val colors = catalog.palette(theme.key)
            check(colors.isDark == dark)
            check(colors.materialColors().primary == colors.accent)
            for (surface in listOf(colors.strip,colors.toolbar,colors.page,colors.sheet,colors.sidebar,colors.field)) {
                check(contrast(colors.accent,surface) >= 4.5f) { "Unreadable ${theme.label}" }
                check(contrast(colors.text,surface) >= 4.5f)
            }
        }
        check(catalog.palette("open-clank").toolbar.toArgb() ==
            (if (dark) 0xff25272c else 0xfffff9e7).toInt())
        if (dark) check(catalog.palette("midnight").strip != catalog.palette("forest").strip)
    }
}

internal fun Instrumentation.colorPickerChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    fun capture(name: String) {
        waitForIdleSync()
        Thread.sleep(500)
        val bitmap = requireNotNull(uiAutomation.takeScreenshot())
        activity.cacheDir.resolve("$name.png").outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG,100,it) }
        bitmap.recycle()
    }
    try {
        colorChecks(activity)
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.appearance = "light"
            model.settings.selectColorTheme("open-clank")
            model.settings.reducedEmojis = true
            model.open(ChromePage.Settings)
        }
        findVisible("Appearance",true)
        findVisible("Paper",true)
        waitForIdleSync()
        val original = UserSettings(activity)
        check(original.colorTheme == "paper" && original.reducedEmojis)
        capture("paper")
        findVisible("Theme",true)
        findVisible("Dark",true)
        waitForIdleSync()
        findVisible("Midnight",true)
        capture("midnight")
        check(UserSettings(activity).appearance == "dark" && UserSettings(activity).colorTheme == "midnight")
        findVisible("Open Clank",true)
        waitForIdleSync()
        check(!UserSettings(activity).reducedEmojis)
        capture("clank")
        val switch = findVisible("Reduced emojis")
        val down = android.os.SystemClock.uptimeMillis()
        for (action in listOf(android.view.MotionEvent.ACTION_DOWN, android.view.MotionEvent.ACTION_UP)) {
            val event = android.view.MotionEvent.obtain(down,android.os.SystemClock.uptimeMillis(),action,
                switch.exactCenterX(),switch.exactCenterY(),0)
            try { sendPointerSync(event) } finally { event.recycle() }
        }
        capture("reduced")
        waitForIdleSync()
        val saved = UserSettings(activity)
        check(saved.reducedEmojis && saved.colorTheme == "open-clank")
        check(org.json.JSONObject(saved.background).getString("pattern") == "clanker-signal-weave")
        check(saved.darkOptions == original.darkOptions)
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
