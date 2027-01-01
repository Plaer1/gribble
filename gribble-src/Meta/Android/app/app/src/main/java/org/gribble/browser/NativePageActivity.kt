package org.gribble.browser

import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.nativeWebsiteSettings
import org.gribble.browser.engine.httpsOrigin
import org.gribble.renderercheck.RenderActivity
import java.io.File
import java.net.URI
import java.security.KeyStore
import java.util.Base64
import javax.net.ssl.TrustManagerFactory
import javax.net.ssl.X509TrustManager

internal fun nativeAddress(input: String): String? {
    val address = input.trim().let { if ("://" in it) it else "https://$it" }
    if (httpsOrigin(address) == null) return null
    val uri = URI(address)
    if (uri.port == 0) return null
    return uri.toASCIIString().takeIf { it.length <= 8192 }
}

internal fun Context.nativePreview(url: String?, privateTab: Boolean): Intent =
    Intent(this,NativePageActivity::class.java).apply {
        if (!privateTab && url != null && url.startsWith("https://"))
            putExtra("suggestion",nativeAddress(url))
    }

internal fun UserSettings.configureWebsiteScripts(launch: ProcessBuilder) {
    if (!javaScriptEnabled) launch.command().add(1, "--disable-scripting")
}

internal fun writeTrustRoots(pem: File) {
    val factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm())
    factory.init(null as KeyStore?)
    val roots = factory.trustManagers.filterIsInstance<X509TrustManager>().first().acceptedIssuers
    check(roots.isNotEmpty())
    val encoder = Base64.getMimeEncoder(64,byteArrayOf(10))
    pem.bufferedWriter().use { out ->
        for (issuer in roots) {
            out.appendLine("-----BEGIN CERTIFICATE-----")
            out.appendLine(encoder.encodeToString(issuer.encoded))
            out.appendLine("-----END CERTIFICATE-----")
        }
    }
}

internal fun Context.configureWebsiteLaunch(launch: ProcessBuilder, home: File) {
    check(launch.command().last() == "about:blank")
    UserSettings(this).configureWebsiteScripts(launch)
    val pem = home.resolve("issuers.pem")
    writeTrustRoots(pem)
    launch.command().add(1,"--certificate=${pem.absolutePath}")
    launch.environment()["GRIBBLE_ANDROID_WEBSITE"] = "1"
}

// Independent of the desktop editor. A website cannot return settings, open
// Android panels or read the regular browser's cookies via this activity.
class NativePageActivity : RenderActivity() {
    private lateinit var address: EditText
    private lateinit var status: TextView
    private lateinit var go: Button
    private lateinit var back: Button
    private lateinit var forward: Button
    private lateinit var reload: Button
    private lateinit var retry: Button
    private lateinit var styleButton: Button
    private var picking = false
    private var displayedOrigin = ""
    private var canGoBack = false
    private var canGoForward = false
    private var pageLoading = false
    private var displayHost: String? = null
    private var stylePanel: android.app.Dialog? = null
    @Volatile private var initialStyle = ""
    private var sessionStyle: String? = null
    private var submitted = false
    private var profile: File? = null

    override fun settingsLocation() = "about:blank"

    override fun rendererHome(): File {
        // RenderActivity serializes the entire process lifetime on one worker.
        val parent = cacheDir.resolve("native-pages")
        parent.mkdirs()
        clearSessions(parent)
        return java.nio.file.Files.createTempDirectory(parent.toPath(),"session-").toFile().also { profile = it }
    }

    companion object {
        fun cleanAbandonedProfiles(cacheDir: File) {
            enqueueRendererWork {
                runCatching { clearSessions(cacheDir.resolve("native-pages")) }
                    .onFailure { android.util.Log.w("NativePage","Session cleanup deferred") }
            }
        }

        internal fun clearSessions(parent: File) {
            check(!java.nio.file.Files.isSymbolicLink(parent.toPath()))
            parent.listFiles()?.filter { it.name.startsWith("session-") }?.forEach { removeSession(it) }
        }

        internal fun removeSession(home: File) {
            // Do not follow the bundled library aliases.
            java.nio.file.Files.walk(home.toPath()).use { paths ->
                paths.sorted(Comparator.reverseOrder()).forEach { java.nio.file.Files.deleteIfExists(it) }
            }
        }
    }

    override fun discardSettings() {
        profile?.let { runCatching { removeSession(it) }.onFailure {
            android.util.Log.w("NativePage","Session cleanup deferred")
        } }
    }

    override fun errorLog(home: File) = home.resolve("hub.log")

    override fun prepareSettings(home: File) {
        org.gribble.browser.engine.AppearancePolicy.stageCompatibility(this,home)
        val settings = home.resolve("XDG_CONFIG_HOME/Ladybird/Settings.json")
        settings.parentFile!!.mkdirs()
        val prefs = UserSettings(this)
        val seed = prefs.nativeWebsiteSettings().put("contentBlockers",
            org.gribble.browser.engine.NativeBlocking.capture(prefs).stage(home))
        initialStyle = websiteStyle(seed)
        settings.writeText(seed.toString())
    }

    override fun configureLaunch(launch: ProcessBuilder, home: File) {
        configureWebsiteLaunch(launch,home)
    }

    override fun addControls(root: LinearLayout) {
        val density = resources.displayMetrics.density
        val pad = (12*density).toInt()
        val height = (48*density).toInt()
        root.setBackgroundColor(Color.rgb(20,32,35))
        fun bar() = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            root.addView(this,-1,-2)
        }
        fun action(row: LinearLayout, caption: String, description: String, click: () -> Unit) =
            Button(this).apply {
                text = caption
                contentDescription = description
                isAllCaps = false
                textSize = 14f
                setTextColor(Color.rgb(87,217,239))
                setBackgroundResource(android.R.drawable.list_selector_background)
                setOnClickListener { click() }
                row.addView(this,LinearLayout.LayoutParams(0,height,1f))
            }
        val nav = bar()
        back = action(nav,uiText("Back"),uiText("Back")) { navigateBack() }
        forward = action(nav,uiText("Forward"),uiText("Forward")) { navigateForward() }
        reload = action(nav,uiText("Reload"),uiText("Reload")) { reloadPage() }
        styleButton = action(nav,uiText("Style"),uiText("Dark Reader and background")) {
            val host = displayHost ?: return@action
            stylePanel = pageStyleDialog(host, sessionStyle ?: initialStyle, initialStyle) { style, reset, mode ->
                if (displayHost == host && !pageLoading && applyPageStyle(style,reset)) {
                    if (mode != 0) {
                        pickerControls(mode)
                        pickElement(mode)
                    }
                    sessionStyle = style
                    true
                } else false
            }.also { it.show() }
        }
        enable(styleButton,false)
        action(nav,uiText("Done"),uiText("Close native preview")) { finish() }
        val entry = bar()
        address = EditText(this).apply {
            hint = uiText("HTTPS address")
            contentDescription = hint
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
            imeOptions = EditorInfo.IME_ACTION_GO or EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING
            importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
            isSingleLine = true
            isSaveEnabled = false
            textSize = 16f
            setSelectAllOnFocus(true)
            setPadding(pad,0,pad,0)
            setText(intent.getStringExtra("suggestion").orEmpty())
            setOnEditorActionListener { _, id, _ ->
                if (id == EditorInfo.IME_ACTION_GO) { submit(); true } else false
            }
        }
        entry.addView(address,LinearLayout.LayoutParams(0,height,4f))
        go = action(entry,uiText("Go"),uiText("Go")) {
            if (picking) pickElement(0) else submit()
        }
        status = TextView(this).apply {
            text = uiText("Gribble · Starting native preview…")
            textSize = 13f
            setTextColor(Color.WHITE)
            setPadding(pad,4,pad,pad/2)
            root.addView(this,-1,-2)
        }
        retry = Button(this).apply {
            text = uiText("Restart preview")
            isAllCaps = false
            visibility = View.GONE
            setOnClickListener {
                isEnabled = false
                intent.putExtra("suggestion",nativeAddress(address.text.toString()))
                recreate()
            }
        }
        root.addView(retry,-1,height)
        for (button in listOf(back,forward,reload,go)) enable(button,false)
    }

    private fun enable(button: Button, enabled: Boolean) {
        button.isEnabled = enabled
        button.alpha = if (enabled) 1f else .45f
    }

    override fun onReady() {
        enable(go,true)
        if (!submitted) status.text = uiText("Gribble · Temporary session with your appearance settings. Avoid sensitive sites.")
    }

    private fun submit() {
        if (!go.isEnabled || picking) return
        val target = nativeAddress(address.text.toString())
        if (target == null) {
            address.error = uiText("Enter an HTTPS address without credentials.")
            return
        }
        submitted = true
        address.error = null
        getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(address.windowToken,0)
        focusPage()
        status.text = uiText("Gribble · Loading…")
        navigate(target)
    }

    private fun pickerControls(mode: Int) {
        val active = mode != 0
        picking = active
        go.text = if (active) uiText("Stop") else uiText("Go")
        go.contentDescription = if (active) uiText("Cancel element picker") else uiText("Go")
        address.isEnabled = !active
        enable(styleButton,!active && displayHost != null && !pageLoading)
        enable(back,!active && canGoBack)
        enable(forward,!active && canGoForward)
        enable(reload,!active)
        if (active) {
            focusPage()
            status.text = if (mode == 2) uiText("Tap to add a background · Stop cancels")
                else uiText("Tap to invert colors · Stop cancels")
        } else status.text = "Gribble · " + displayedOrigin
    }

    override fun onPickerFinished() {
        if (picking) pickerControls(0)
    }

    override fun onNavigation(url: String, loading: Boolean, canBack: Boolean, canForward: Boolean) {
        if (!submitted && url.isEmpty()) return
        if (!address.hasFocus()) {
            address.setText(url)
            address.setSelection(0)
        }
        val host = org.gribble.browser.data.appearanceHost(url)
        if (host != displayHost || loading) stylePanel?.dismiss()
        canGoBack = canBack
        canGoForward = canForward
        pageLoading = loading
        displayHost = host
        if (picking && !loading) return
        enable(styleButton,!loading && host != null && initialStyle.isNotEmpty())
        enable(back,canBack)
        enable(forward,canForward)
        enable(reload,url.isNotEmpty())
        displayedOrigin = httpsOrigin(url) ?: if (url.startsWith("http://")) uiText("HTTP · Insecure") else uiText("No HTTPS origin")
        status.text = "Gribble · " + (if (loading) uiText("Loading · ") else "") + displayedOrigin
    }

    override fun onDestroy() {
        stylePanel?.dismiss()
        super.onDestroy()
    }

    override fun renderFailed(error: Exception) {
        picking = false
        stylePanel?.dismiss()
        enable(styleButton,false)
        for (button in listOf(back,forward,reload,go)) enable(button,false)
        status.text = uiText("Gribble · Preview stopped")
        address.isEnabled = false
        retry.visibility = View.VISIBLE
        super.renderFailed(Exception(uiText("The website renderer stopped. Restart the preview or tap Done to return to Gribble.")))
    }
}
