package org.gribble.browser

import android.app.Activity
import android.content.Intent
import org.gribble.browser.ui.pages.DataRemoval
import android.content.Context
import android.graphics.Color
import android.widget.Button
import android.widget.LinearLayout
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.phonePlacements
import org.gribble.browser.data.desktopDraft
import org.gribble.browser.data.desktopPermissions
import org.gribble.renderercheck.RenderActivity
import java.io.File

private fun Context.desktopHome() = File(filesDir, "desktop-editor")
private fun File.draft() = resolve("XDG_CONFIG_HOME/Ladybird/Settings.json")
internal fun Context.desktopDraftFile() = desktopHome().draft()

internal fun Context.permissionDraftFile() = desktopDraftFile().resolveSibling("Permissions.json")

internal fun desktopSite(url: String?, isPrivate: Boolean): String? =
    if (isPrivate) null else org.gribble.browser.engine.httpsOrigin(url)

class DesktopSettingsActivity : RenderActivity() {
    private val site by lazy { desktopSite(intent.getStringExtra("siteOrigin"),false) }

    override fun settingsLocation(): String {
        val section = intent.getStringExtra("section")
        val anchor = when (section) {
            "dark" -> "force-dark-controls"
            "search","tabs","memory","mouse","privacy","permissions","blocking","languages","feedback","advanced" -> section
            else -> "appearance"
        }
        val url = "about:settings"
        val params = listOfNotNull(site?.let { "site=" + android.net.Uri.encode(it) },
            "background=1".takeIf { section == "background" })
        return url + (if (params.isEmpty()) "" else params.joinToString("&","?")) + "#" + anchor
    }

    private val finder = SettingFinder(this,::jumpToSetting)
    private lateinit var jumpButton: Button
    private var firstFrame = false
    private var settingsLoaded = false
    private var applyTicket = 0
    private var checkingDraft = false
    private val checkTimeout = Runnable {
        if (checkingDraft) {
            checkingDraft = false
            enableEditorIfReady()
            android.widget.Toast.makeText(this,uiText("Settings are still busy. Try Apply again."),android.widget.Toast.LENGTH_LONG).show()
        }
    }
    private val controls = PhoneControls()
    private var destination: String? = null
    private var review: String? = null

    private var phonePosition: String? = null
    private var services: String? = null
    private val saved by lazy { UserSettings(this) }

    override fun editorQuery(message: String): Boolean? {
        if (message.startsWith("phone-apply/")) {
            if (!checkingDraft || isFinishing || isDestroyed) return false
            val outcome = message.removePrefix("phone-apply/$applyTicket/")
            if (outcome !in setOf("ready","review","busy","dialog")) return false
            checkingDraft = false
            applyButton.removeCallbacks(checkTimeout)
            if (outcome == "ready") {
                // Reply to the private confirmation before sending the commit.
                applyButton.post { if (!isFinishing && !isDestroyed) applySettings() }
            } else {
                enableEditorIfReady()
                val hint = when (outcome) {
                    "dialog" -> uiText("Close the open dialog before applying settings.")
                    "busy" -> uiText("Gribble is still validating changes. Try Apply again.")
                    else -> null
                }
                if (hint != null) android.widget.Toast.makeText(this,hint,android.widget.Toast.LENGTH_LONG).show()
            }
            return true
        }
        if (message == "phone-settings-loaded") {
            if (!settingsLoaded) {
                settingsLoaded = true
                enableEditorIfReady()
            }
            return true
        }
        if (message.startsWith("phone-schedule/")) {
            if (message.length > 1024) return false
            return runCatching {
                val fields = org.gribble.browser.engine.scheduleFields(org.json.JSONObject(message.substringAfter('/')))
                org.gribble.browser.engine.scheduleDecision(this,fields)
            }.getOrNull() ?: false
        }
        if (message.startsWith("finder/") || message.startsWith("finder-busy/")) return finder.receive(message)
        if (message.startsWith("phone-control/")) return controls.stage(message)
        if (message.startsWith("cancel-panel/")) {
            if (destination == message.substringAfter('/')) destination = null
            return true
        }
        if (message == "open-panel/dark-css") {
            if (site == null) return false
            destination = "dark-css"
            return true
        }
        if (message.startsWith("open-panel/") && org.gribble.browser.ui.pages.RuleFile.entries.any { it.accepts(message.substringAfter('/')) }) {
            destination = message.substringAfter('/')
            return true
        }
        if (message in setOf("open-panel/filter-lists", "open-panel/blocking-log", "open-panel/memory", "open-panel/touch", "open-panel/search-export", "open-panel/scripts", "open-panel/feedback", "open-panel/advanced", "open-panel/dark-import",
                "open-panel/dark-export", "open-panel/dark-update", "open-panel/dark-restore", "open-panel/scene", "open-panel/favorites", "open-panel/dashboard-files")) {
            destination = message.substringAfter('/')
            return true
        }
        if (message.startsWith("phone-tabs/")) {
            val position = message.substringAfterLast('/')
            if (position !in phonePlacements) return false
            return when (message) {
                "phone-tabs/is/$position" -> (phonePosition ?: saved.phoneTabs) == position
                "phone-tabs/set/$position" -> { phonePosition = position; true }
                else -> false
            }
        }
        // Keep the headless profile offline. Only the three phone switches are exchanged.
        if (message == "phone-services/enabled") return services?.get(0)?.let { it == '1' } ?: saved.automaticConnections
        if (message == "phone-services/lists") return services?.get(1)?.let { it == '1' } ?: saved.autoFilters
        if (message == "phone-services/dark") return services?.get(2)?.let { it == '1' } ?: saved.allowDataChecks
        if (message.matches(Regex("phone-services/[01]{3}"))) {
            services = message.takeLast(3)
            return true
        }
        if (message != "review-data/cancel" && DataRemoval.fromEditor(message) == null) return null
        review = message.takeUnless { it == "review-data/cancel" }
        return true
    }

    private lateinit var applyButton: Button

    override fun rendererHome() = desktopHome()

    override fun prepareSettings(home: File) {
        org.gribble.browser.engine.AppearancePolicy.stageCompatibility(this,home)
        val draft = home.draft()
        draft.parentFile!!.mkdirs()
        val settings = UserSettings(this)
        // The browser extracts a fresh private resource tree on each launch.
        // Only built-in names that the device can render enter this isolated module.
        val appearance = home.resolve("share/Lagom/ladybird/about-pages/settings/appearance.js")
        require(appearance.isFile)
        val families = org.json.JSONArray(org.gribble.browser.data.desktopFonts.values.filter { it.isNotEmpty() })
        appearance.appendText("\nconst androidBrowserFontFamilies = $families;\n")
        val dark = appearance.resolveSibling("force-dark.js")
        require(dark.isFile)
        dark.appendText("\nfunction phoneScheduleActive(fields) { return confirm('phone-schedule/' + JSON.stringify(fields)); }\n")
        val isolated = androidx.webkit.WebViewFeature.isFeatureSupported(androidx.webkit.WebViewFeature.MULTI_PROFILE)
        val module = home.resolve("share/Lagom/ladybird/about-pages/settings/privacy.js")
        require(module.isFile)
        val initial = controls.seed(settings,isolated)
            .put("dashboard",org.gribble.browser.data.WidgetLayout.editorSeed(settings))
            .put("tabEngine",intent.getStringExtra("tabEngine")?.takeIf { it == "Gribble" || it == "WebView" })
        module.appendText("\ninstallPhoneControls($initial);\nwaitForPhoneSettings();\n")
        draft.writeText(settings.desktopDraft().toString())
        permissionDraftFile().writeText(settings.desktopPermissions().toString())
    }

    override fun addControls(root: LinearLayout) {
        val bar = LinearLayout(this).apply {
            gravity = android.view.Gravity.CENTER_VERTICAL
            setBackgroundColor(Color.rgb(28, 31, 37))
        }
        bar.addView(Button(this).apply {
            text = uiText("Cancel")
            setOnClickListener { finish() }
        })
        jumpButton = Button(this).apply {
            text = uiText("Loading settings…")
            isAllCaps = false
            setBackgroundColor(Color.TRANSPARENT)
            setTextColor(Color.WHITE)
            isEnabled = false
            setOnClickListener { finder.open() }
        }
        bar.addView(jumpButton, LinearLayout.LayoutParams(0, -2, 1f))
        applyButton = Button(this).apply {
            text = uiText("Apply")
            isEnabled = false
            setOnClickListener {
                isEnabled = false
                jumpButton.isEnabled = false
                finder.close()
                checkingDraft = true
                applyTicket = if (applyTicket == Int.MAX_VALUE) 1 else applyTicket + 1
                applyButton.postDelayed(checkTimeout,11000)
                // Index 511 is reserved for draft review in android-finder.js.
                jumpToSetting(511,applyTicket)
            }
        }
        bar.addView(applyButton)
        root.addView(bar, -1, -2)
    }

    override fun renderFailed(error: Exception) {
        super.renderFailed(error)
        setResult(Activity.RESULT_FIRST_USER)
        finish()
    }

    override fun discardSettings() {
        desktopDraftFile().delete()
        permissionDraftFile().delete()
    }

    override fun onDestroy() {
        checkingDraft = false
        if (::applyButton.isInitialized) applyButton.removeCallbacks(checkTimeout)
        finder.close()
        super.onDestroy()
    }

    override fun onReady() {
        // LiveSurface also calls this after a failed commit.
        firstFrame = true
        enableEditorIfReady()
    }

    private fun enableEditorIfReady() {
        if (!firstFrame || !settingsLoaded || isFinishing || isDestroyed) return
        jumpButton.text = uiText("Find setting ▾")
        applyButton.isEnabled = true
        jumpButton.isEnabled = true
    }
    override fun onSaved() {
        val result = Intent()
            .putExtra("phoneControls",controls.result())
            .putExtra("siteOrigin",site)
            .putExtra("phonePosition",phonePosition)
            .putExtra("settingsDestination",destination)
            .putExtra(DataRemoval.EXTRA,review)
            .putExtra("phoneServices",services)
        setResult(Activity.RESULT_OK,result)
        finish()
    }
}
