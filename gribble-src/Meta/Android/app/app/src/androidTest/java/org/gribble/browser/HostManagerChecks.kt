package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal fun Instrumentation.hostDialogChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    val original = prefs.darkOverrides
    val draft = prefs.desktopDraft()
    draft.getJSONObject("content")
        .put("forceDarkPerHost",JSONObject("""{"amber.invalid":true,"blue.invalid":false,"long-host.for-layout-testing.invalid":true}"""))
        .put("zoomPerHost",JSONObject("""{"amber.invalid":1.17,"blue.invalid":1.62}"""))
    val content = runHubEditor(app,ui,draft,"content","host-dialogs","about:settings#appearance").getJSONObject("content")
    check(content.getJSONObject("forceDarkPerHost").length()==0)
    val sizes = content.getJSONObject("zoomPerHost")
    check(sizes.length()==1 && sizes.getDouble("amber.invalid")==1.23)
    check(UserSettings(app).darkOverrides==original)
}

internal fun Instrumentation.hostSheetChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val activity = startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    lateinit var model: BrowserModel
    fun click(label: String) { findVisible(label,true); waitForIdleSync() }
    fun capture(name: String) {
        Thread.sleep(1450)
        val image = checkNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("host-$name.png").outputStream().use { image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it) }
        } finally { image.recycle() }
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.newTab("",false,gribble=false)
            model.settings.darkOverrides="""{"amber.invalid":true,"blue.invalid":false,"long-host.for-layout-testing.invalid":true}"""
            model.settings.siteTextSizes="""{"amber.invalid":117,"blue.invalid":162}"""
            model.showDarkSettings()
        }
        click("Dark Reader overrides (3)")
        capture("dark")
        click("Off for amber.invalid")
        ui { check(model.settings.darkChoice("amber.invalid",false)==false) }
        click("Filter sites")
        sendStringSync("blue")
        findVisible("blue.invalid")
        click("Reset all (3)")
        findVisible("This includes sites hidden by the filter.")
        click("Cancel")
        click("Reset blue.invalid")
        ui {
            check(model.settings.darkChoice("blue.invalid",false)==null)
            check(model.settings.darkChoice("amber.invalid",false)==false)
        }
        click("Done")
        ui { model.closePage() }
        findVisible("Customize dashboard")
        ui { model.editDashboard() }
        click("Jump to section")
        click("Website size")
        click("Website size overrides (2)")
        capture("sizes")
        click("Edit amber.invalid, 117%")
        sendStringSync("123")
        click("Apply")
        ui { check(model.settings.textSize("amber.invalid",false)==123) }
        click("Reset blue.invalid")
        click("Done")
        ui { model.closePage() }
        findVisible("Customize dashboard")
        ui {
            model.newTab("",true,gribble=false)
            model.settings.privateDarkChoices=mapOf("private.invalid" to false)
            model.settings.privateTextSizes=mapOf("private.invalid" to 144)
            model.showDarkSettings()
        }
        click("Temporary Dark Reader overrides (1)")
        click("Reset all (1)")
        click("Reset all")
        ui {
            check(model.settings.privateDarkChoices.isEmpty())
            check(model.settings.privateTextSizes["private.invalid"] == 144)
            val saved = UserSettings(app)
            check(JSONObject(saved.darkOverrides).length()==2 && saved.darkChoice("amber.invalid",false)==false)
            check(JSONObject(saved.siteTextSizes).length()==1 && saved.textSize("amber.invalid",false)==123)
        }
    } finally { ui { activity.finish() } }
}
