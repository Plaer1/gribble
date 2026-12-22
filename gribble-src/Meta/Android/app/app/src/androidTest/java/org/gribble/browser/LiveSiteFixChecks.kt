package org.gribble.browser

import android.app.Instrumentation
import android.content.Context
import android.os.SystemClock
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.engine.Compatibility

internal fun Instrumentation.liveSiteFixChecks(context: Context, model: BrowserModel,
    ui: (() -> Unit) -> Unit, await: (String, () -> Boolean) -> Unit) {
    val tab = requireNotNull(model.engine.nativeTab)
    val original = requireNotNull(tab.surface)
    val bundled = AppearancePolicy.data(context).getString("dataId")
    val fixture = testFixes(context)

    // Count the mint dashed border in the rendered page, excluding Android chrome.
    fun checkPage(id: String, border: Boolean) {
        await("accepted data $id") {
            tab.siteFixId == id && !tab.fixWarning && !tab.updatingFixes && !model.compatibility.busy
        }
        val deadline = SystemClock.elapsedRealtime() + 8000
        val location = IntArray(2)
        var pixels: Int
        do {
            SystemClock.sleep(450)
            ui {
                check(tab.surface === original && model.engine.nativeTab === tab)
                check(!tab.back && !tab.forward && !tab.loading && tab.url == "https://example.com/")
                original.getLocationOnScreen(location)
            }
            val image = requireNotNull(uiAutomation.takeScreenshot())
            pixels = 0
            try {
                val row = IntArray(image.width)
                for (y in location[1].coerceAtLeast(0) until minOf(image.height,location[1]+original.height) step 3) {
                    image.getPixels(row,0,image.width,0,y,image.width,1)
                    for (color in row) {
                        if ((color shr 16 and 255) < 40 && (color shr 8 and 255) > 225 &&
                            (color and 255) in 108..165) pixels++
                    }
                }
            } finally { image.recycle() }
            if (if (border) pixels > 1500 else pixels < 100) return
        } while (SystemClock.elapsedRealtime() < deadline)
        error("Expected border=$border for $id, sampled $pixels matching pixels")
    }

    try {
        checkPage(bundled,false)
        val installed = AppearancePolicy.install(context,fixture).getString("dataId")
        check(installed != bundled)
        ui { model.engine.refreshAppearance() }
        checkPage(installed,true)
        ui { model.compatibility.restore() }
        checkPage(bundled,false)
        AppearancePolicy.install(context,fixture)
        ui {
            model.engine.refreshAppearance()
            model.compatibility.restore()
        }
        checkPage(bundled,false)

        // A missing cache makes Hub fall back to bundled data. Preserve the page
        // and let the user retry once the cache is readable again.
        AppearancePolicy.install(context,fixture)
        Compatibility.clear(context)
        ui { model.engine.refreshAppearance() }
        await("site fix warning") { tab.fixWarning && !tab.updatingFixes }
        AppearancePolicy.install(context,fixture)
        ui { tab.retrySiteFixes() }
        checkPage(installed,true)
        ui { model.compatibility.restore() }
        checkPage(bundled,false)
    } finally {
        AppearancePolicy.reset(context)
    }
}
