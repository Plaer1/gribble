package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.view.KeyEvent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.json.JSONObject

private fun Instrumentation.enterDraft(label: String, value: String) {
    findVisible(label)
    uiAutomation.waitForIdle(400,5000)
    replaceInput(0,value)
}

internal fun Instrumentation.darkDraftChecks(app: Application, ui: (() -> Unit) -> Unit) {
    var activity=startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    val original=UserSettings(app).darkOptions
    fun click(label: String) { findVisible(label,true) }
    fun jump(section: String) { click("Jump to section"); click(section) }
    fun back() {
        ui { activity.onBackPressedDispatcher.onBackPressed() }
        uiAutomation.waitForIdle(300,4000)
    }
    fun recreate() {
        val monitor=addMonitor(MainActivity::class.java.name,null,false)
        try {
            ui { activity.recreate() }
            activity=requireNotNull(waitForMonitorWithTimeout(monitor,30000) as? MainActivity)
        } finally { removeMonitor(monitor) }
    }
    fun saved() = JSONObject(UserSettings(app).darkOptions)
    try {
        ui {
            model=ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.darkOptions=AppearancePolicy.defaults
            model.newTab("https://example.com/",false,gribble=false)
            model.showDarkSettings()
        }
        jump("Presets and site profiles")
        click("New preset")
        findVisible("Preset name")
        replaceInput(0,"Night sky")
        replaceInput(1,"example.com")
        ui {
            val draft=requireNotNull(model.darkDrafts.profile)
            check(draft.label=="Night sky" && draft.sites=="example.com")
            draft.colors=JSONObject(draft.colors).put("brightness",121.5).put("stylesheet","/*"+"x".repeat(120000)+"*/").toString()
        }
        recreate()
        findVisible("Night sky")
        findVisible("example.com")
        check(saved().getJSONArray("presets").length()==0)
        sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
        click("Keep editing")
        click("Save")
        findVisible("Night sky")
        val preset=saved().getJSONArray("presets").getJSONObject(0)
        val theme=preset.getJSONObject("theme")
        check(theme.getDouble("brightness")==121.5 && theme.getString("stylesheet").length==120004)
        click("New site profile")
        findVisible("Site patterns")
        replaceInput(0,"edited.example.com")
        ui { check(model.engine.load("https://example.org/",model.activeTabId)) }
        recreate()
        findVisible("edited.example.com")
        ui { check(model.activeTab?.url?.startsWith("https://example.org")==true) }
        val before=UserSettings(app).darkOptions
        ui { model.settings.darkOptions=JSONObject(before).put("detectDarkTheme",true).toString() }
        findVisible("Saved settings changed. Copy any edits you want to keep, then cancel and reopen this profile.")
        click("Cancel")
        check(saved().getJSONArray("customThemes").length()==0)
        ui { check(model.darkDrafts.profile==null) }
        ui { model.settings.darkOptions=AppearancePolicy.defaults }
        jump("Typography and CSS")
        val style="p { color: #abc; }"
        val invalid="@import url(https://example.invalid/style.css);"
        enterDraft("Custom stylesheet",invalid)
        click("Apply")
        uiAutomation.waitForIdle(350,5000)
        ui {
            val css=requireNotNull(model.darkDrafts["stylesheet"])
            check(css.value==invalid && css.error?.contains("@import")==true)
            check(saved().getJSONObject("theme").getString("stylesheet").isEmpty())
        }
        recreate()
        findVisible(invalid)
        replaceInput(0,style)
        jump("Site rules")
        enterDraft("Always enable","example.org")
        jump("Compatibility data")
        enterDraft("Dark sites","example.net")
        recreate()
        findVisible("example.net")
        ui { check(model.darkDrafts.unsaved.size==3) }
        click("Apply")
        uiAutomation.waitForIdle(300,4000)
        check(saved().getJSONObject("localFixes").getString("darkSites")=="example.net")
        check(saved().getJSONArray("enabledFor").length()==0)
        click("Search settings")
        findVisible("Search settings")
        back()
        ui { check(model.darkDrafts["stylesheet"]?.value==style) }
        jump("Typography and CSS")
        findVisible(style)
        click("Apply")
        uiAutomation.waitForIdle(300,4000)
        check(saved().getJSONObject("theme").getString("stylesheet")==style)
        ui {
            val options=JSONObject(model.settings.darkOptions)
            options.getJSONArray("enabledFor").put("changed.invalid")
            model.settings.darkOptions=options.toString()
        }
        jump("Site rules")
        findVisible("Replace saved value")
        repeat(7) { back() }
        click("Review Always enable")
        findVisible("example.org")
        back()
        back()
        click("Discard and close")
        ui {
            check(model.openPage==ChromePage.None && model.darkDrafts.unsaved.isEmpty())
            check(saved().getJSONArray("enabledFor").getString(0)=="changed.invalid")
            model.newTab("https://private.invalid/",true,gribble=false)
            model.showDarkSettings()
        }
        jump("Presets and site profiles")
        click("New site profile")
        findVisible("Site patterns")
        ui {
            check(model.activeTab?.isPrivate==true)
            check(requireNotNull(model.darkDrafts.profile).sites.isEmpty())
        }
        click("Cancel")
    } finally {
        ui { model.settings.darkOptions=original; model.closePage(); activity.finish() }
        waitForIdleSync()
    }
}
