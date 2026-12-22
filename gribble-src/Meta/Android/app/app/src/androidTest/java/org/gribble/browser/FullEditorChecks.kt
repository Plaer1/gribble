package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import java.io.File
import java.nio.file.Files
import java.util.concurrent.TimeUnit.SECONDS
import kotlin.concurrent.thread
import org.gribble.browser.data.*
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.renderercheck.LiveSurface
import org.gribble.renderercheck.RenderActivity
import org.gribble.renderercheck.applyEditorDraft
import org.json.JSONObject

internal fun Instrumentation.fullEditorChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    val originalPin = prefs.pinScrollbars
    val draft = prefs.desktopDraft()
    draft.getJSONObject("appearance").put("alwaysShowScrollbars",false)
    draft.getJSONObject("tabs").put("tabStackPresentation","two-level")
        .put("focusPageOnNewTab",false).put("showTitleBarOnEachTile",true).put("tilingEnabled",false).put("stackingEnabled",true).put("stackingDropDelayMs",450).put("autoOpenStackEditor",false)
        .put("showTabPreviewPopup",true).put("showTabMemoryUsage",false).put("switchTabsByScrolling",false)
    val base = JSONObject(AppearancePolicy.defaults)
    val theme = base.getJSONObject("theme").toString()
    val first = ThemeProfile(base,true).save("Forest","example.com",theme)
    val id = first.getJSONArray("presets").getJSONObject(0).getString("id")
    val pair = ThemeProfile(first,true).save("Lake","example.com/docs",theme)
    val general = ThemeProfile(pair,false).save("","example.com",theme,id)
    val seed = ThemeProfile(general,false).save("","example.com/docs",theme)
    draft.getJSONObject("content").put("forceDarkOptions",seed)
    val saved = runHubEditor(app,ui,draft,"force-dark","full-editor","about:settings#force-dark-controls")
    check(saved.getJSONObject("tabs").getString("tabStackPresentation") == "compact")
    val options = saved.getJSONObject("content").getJSONObject("forceDarkOptions")
    check(options.getJSONObject("theme").getString("selectionColor")=="")
    check(options.getJSONObject("theme").getString("scrollbarColor")=="auto")
    check(ThemeProfile(options,true,0).name=="Lake")
    check(ThemeProfile(options,false,1).presetId==id)
    check(JSONObject(ThemeProfile(options,false,0).theme).getString("selectionColor")=="#aabbcc")
    val original = prefs.darkOptions
    val restoreTabs = prepareTabChanges(prefs.desktopTabs())
    try {
        val keys = setOf(JSONObject(prefs.background).getString("pattern"))
        prefs.prepareDesktopChanges(saved,prefs.desktopPermissions(),keys,prefs.background)(prefs)
        check(prefs.pinScrollbars)
        check(prefs.focusPageOnNewTab)
        check(prefs.stackPresentation == "compact")
        check(!prefs.hoverPreview && prefs.previewMemory && prefs.wheelSwitch)
        check(!prefs.tileTitles && prefs.dragTiles && !prefs.dragStacks && prefs.stackDelay=="650" && prefs.autoNameStack)
        for (delay in listOf(99,2001)) {
            check(runCatching { prepareTabChanges(prefs.desktopTabs().put("stackingDropDelayMs",delay)) }.isFailure)
        }
        check(JSONObject(ThemeProfile(JSONObject(prefs.darkOptions),false,0).theme).getString("selectionColor")=="#aabbcc")
    } finally { prefs.pinScrollbars = originalPin; prefs.darkOptions = original; restoreTabs(prefs) }
}

internal fun Instrumentation.runHubEditor(app: Application, ui: (() -> Unit) -> Unit, draft: JSONObject,
                                         script: String, fixture: String, destination: String): JSONObject {
    val activity = startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
    val home = Files.createTempDirectory(app.cacheDir.toPath(),"editor-test-").toFile()
    lateinit var view: LiveSurface
    var hub: Process? = null
    try {
        ui {
            view = LiveSurface(activity) { _,_,_,_,_,_ -> }
            // Match the integrated settings viewport even in the isolated Hub.
            val frame = android.widget.FrameLayout(activity)
            frame.setOnApplyWindowInsetsListener { parent, insets ->
                val bars = insets.getInsets(android.view.WindowInsets.Type.systemBars() or
                    android.view.WindowInsets.Type.ime() or android.view.WindowInsets.Type.displayCutout())
                parent.setPadding(bars.left,bars.top,bars.right,bars.bottom)
                insets
            }
            frame.addView(view)
            activity.setContentView(frame)
        }
        val launch = ProcessBuilder(File(app.applicationInfo.nativeLibraryDir,"libladybird-hub.so").path,
            "--headless=manual","--force-cpu-painting","--window-width=400","--window-height=800",
            destination)
        launch.environment()["GRIBBLE_ANDROID_VIEWPORT"]="1"
        view.prepare(home)
        RenderActivity.prepareRuntime(activity,home,launch,home.resolve("hub.log")) { false }
        val module = home.resolve("share/Lagom/ladybird/about-pages/settings")
        // The fixture has no phone preference bar to answer these two unrelated initial queries.
        for (name in listOf("services","tabs")) module.resolve("$name.js").appendText("\nfunction confirm() { return false; }\n")
        module.resolve("$script.js").appendText(context.assets.open("$fixture.js").bufferedReader().use { it.readText() })
        val file = home.resolve("XDG_CONFIG_HOME/Ladybird/Settings.json")
        file.parentFile!!.mkdirs()
        file.writeText(draft.toString())
        val process = launch.start()
        hub = process
        val pump = thread { view.pump(process) {} }
        if (fixture=="full-editor" || fixture=="policy-source") {
            findVisible("GRIBBLE-CHECK draft",attempts=150)
            findVisible(app.getString(android.R.string.ok),true)
            Thread.sleep(500)
            val frame = checkNotNull(uiAutomation.takeScreenshot())
            try {
                app.cacheDir.resolve(if (fixture=="full-editor") "filter-editor.png" else "policy-source.png").outputStream().use {
                    frame.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
                }
            } finally { frame.recycle() }
        }
        findVisible("GRIBBLE-CHECK pass",attempts=200)
        findVisible(app.getString(android.R.string.ok),true)
        waitForIdleSync()
        ui { view.applyEditorDraft() }
        check(process.waitFor(5,SECONDS) && process.exitValue()==0)
        pump.join(2000)
        return JSONObject(file.readText())
    } finally {
        ui { view.stop(); activity.finish() }
        hub?.let { if (!it.waitFor(2,SECONDS)) it.destroyForcibly() }
        NativePageActivity.removeSession(home)
    }
}
