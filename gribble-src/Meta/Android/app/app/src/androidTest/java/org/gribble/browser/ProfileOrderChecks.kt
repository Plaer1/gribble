package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.ThemeProfile
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.themeMatch
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun Instrumentation.profileOrderChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val activity = startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    val original = UserSettings(app).darkOptions
    val url = "https://example.com/"
    val base = JSONObject(AppearancePolicy.defaults)
    val theme = base.getJSONObject("theme").toString()
    val preset = ThemeProfile(base,true).save("Night","example.com",theme)
    val first = ThemeProfile(preset,false).save("","example.com",theme)
    val seed = ThemeProfile(first,false).save("","other.invalid\nhttps://example.com",theme)
    fun jump(section: String) {
        findVisible("Jump to section",true)
        findVisible(section,true)
    }
    try {
        ui {
            val model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.newTab(url,false,gribble=false)
            model.settings.darkOptions = seed.toString()
            model.showDarkSettings()
        }
        jump("Current site")
        findVisible("Matched pattern · example.com")
        findVisible("Edit matching site profile",true)
        findVisible("Edit site profile")
        replaceInput(0,"cancel.invalid")
        findVisible("Cancel",true)
        uiAutomation.waitForIdle(350,5000)
        check(UserSettings(app).darkOptions == seed.toString())
        jump("Presets and site profiles")
        findVisible("Filter by site or preset",true)
        sendStringSync("other.invalid https")
        findVisible("1 of 3 · Clear to reorder")
        findVisible("other.invalid")
        val frame = requireNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("filter-quick.png").outputStream().use {
                frame.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { frame.recycle() }
        findVisible("Clear filter",true)
        uiAutomation.waitForIdle(250,3000)
        if (activity.window.decorView.rootWindowInsets.isVisible(android.view.WindowInsets.Type.ime()))
            sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK)
        findVisible("Move example.com down",true)
        findVisible("Selected for this site · https://example.com")
        val prefs = UserSettings(app)
        check(!AppearancePolicy.evaluate(app,prefs,url).has("themeSource"))
        val source = AppearancePolicy.evaluate(app,prefs,url,includeThemeSource=true).getJSONObject("themeSource")
        check(source.getInt("pattern")==1)
        val match = requireNotNull(JSONObject(prefs.darkOptions).themeMatch(source))
        check(!match.preset && match.index==0 && match.pattern=="https://example.com")
        jump("Current site")
        findVisible("Matched pattern · https://example.com")
        findVisible("Edit matching site profile",true)
        findVisible("Edit site profile")
        replaceInput(0,"other.invalid")
        findVisible("Save",true)
        findVisible("Matched pattern · example.com")
        findVisible("Edit matching site profile",true)
        findVisible("Edit site profile")
        replaceInput(0,"another.invalid")
        findVisible("Save",true)
        findVisible("Preset · Night")
        findVisible("Edit matching preset",true)
        findVisible("Edit preset")
        replaceInput(1,"preset.invalid")
        findVisible("Save",true)
        findVisible("Main theme selected")
    } finally {
        ui {
            ViewModelProvider(activity)[BrowserModel::class.java].settings.darkOptions=original
            activity.finish()
        }
        waitForIdleSync()
    }
}
