package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import org.gribble.browser.data.appearanceHost
import org.gribble.browser.data.setDarkChoice
import org.gribble.browser.data.backgroundOnly
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.data.ThemeProfile
import org.gribble.browser.data.themeMatch
import org.gribble.browser.data.sitePatterns
import org.gribble.browser.data.toggleSitePattern
import org.gribble.browser.engine.SiteTheme
import org.gribble.browser.engine.httpsOrigin
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ProfileEdit
import org.json.JSONArray
import org.json.JSONObject

private fun lines(value: String) = JSONArray(value.lines().map(String::trim).filter(String::isNotEmpty))
private fun JSONArray.text() = List(length()) { getString(it) }.joinToString("\n")

@Composable
internal fun DarkSettings(model: BrowserModel, action: String?, consume: () -> Unit) {
    val prefs = model.settings
    val context = LocalContext.current
    val options = JSONObject(prefs.darkOptions)
    val theme = options.getJSONObject("theme")
    val overrides = JSONObject(prefs.darkOverrides)
    val url = model.activeTab?.url.orEmpty()
    val host = appearanceHost(url)
    val temporary = model.activeTab?.isPrivate == true
    val choices = if (temporary) prefs.privateDarkChoices else remember(prefs.darkOverrides) {
        overrides.keys().asSequence().associateWith { overrides.getBoolean(it) }
    }
    val choiceKey = Triple(if (temporary) prefs.privateDarkChoices else null,
        prefs.backgroundOnlyHosts, if (temporary) prefs.privateBackgroundOnly else null)
    var schemes by remember { mutableStateOf<JSONObject?>(null) }
    var revision by remember { mutableStateOf("") }
    val scope = rememberCoroutineScope()
    val updates = model.compatibility
    val busy = updates.busy
    var error by remember { mutableStateOf("") }
    // Keep the evaluated stylesheet stable while Android's file picker is open.
    val drafts = model.darkDrafts
    var pendingCss by drafts::pendingCss
    val saveCss = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("text/css")) { uri ->
        val snapshot = pendingCss
        pendingCss = null
        if (uri != null && snapshot == null) {
            Toast.makeText(context,uiText("Export expired. Choose Export again."),Toast.LENGTH_LONG).show()
        } else if (uri != null && snapshot != null) scope.launch {
            runCatching { withContext(Dispatchers.IO) {
                requireNotNull(context.contentResolver.openOutputStream(uri,"wt")).bufferedWriter().use { it.write(snapshot) }
            } }.onFailure { Toast.makeText(context,uiText("Could not save stylesheet."),Toast.LENGTH_LONG).show() }
        }
    }
    fun export(css: String) {
        pendingCss = css
        saveCss.launch("gribble-site.css")
    }
    LaunchedEffect(updates.generation) {
        runCatching { withContext(Dispatchers.Default) { AppearancePolicy.data(context) } }
            .onSuccess { schemes = it.getJSONObject("schemes"); revision = it.getString("revision") }
            .onFailure { error = it.message.orEmpty() }
    }
    fun publish(updated: JSONObject) {
        val normalized = AppearancePolicy.request("normalize", JSONObject().put("options",updated))
        prefs.darkOptions = normalized.getJSONObject("options").toString()
        model.engine.refreshAppearance()
    }
    fun commit(updated: JSONObject = options) {
        runCatching { publish(updated) }.onFailure { error = it.message.orEmpty() }
    }
    fun set(key: String,value: Any) {
        theme.put(key,value)
        commit()
    }
    fun choose(name: String, enabled: Boolean?, only: Boolean = false) {
        prefs.setDarkChoice(name,temporary,enabled,only)
        model.engine.refreshAppearance()
    }
    Section("Dark Reader") {
        Toggle(uiText("Recolor websites"),prefs.darkEnabled,uiText("Use Gribble’s site rules and theme settings."),model::updateForceDark)
        if (!prefs.javaScriptEnabled) Note(uiText("Enable JavaScript in Permissions to apply themes in WebView."))
        if (temporary) Note(uiText("Site choices last until the last no-history tab closes. The master switch, theme, lists and profiles are saved for all tabs."))
        if (host != null) {
            val engine = model.activeTab?.engineName
            when (model.engine.siteTheme(model.activeTabId)) {
                SiteTheme.Dark -> Note(uiText("%1 · Dark mode applied", engine))
                SiteTheme.Light -> Note(uiText("%1 · Light mode applied", engine))
                SiteTheme.Original -> Note(if (prefs.backgroundOnly(host,temporary)) uiText("Site colors kept") else uiText("%1 · Using this site’s own dark theme", engine))
                null -> Unit
            }
        }
        val modes = mapOf("true" to uiText("Always on"), "false" to uiText("Always off"),
            "background" to uiText("Background only"))
        fun selected(name: String) = if (name in choices && prefs.backgroundOnly(name,temporary)) "background"
            else choices[name]?.toString() ?: "default"
        fun applyChoice(name: String, mode: String) {
            if (mode == "background") choose(name,false,true) else choose(name,mode.toBooleanStrictOrNull())
        }
        if (host != null) Choice(host,selected(host),
            mapOf("default" to if (temporary) uiText("Use regular choice") else uiText("Use default")) + modes) {
            applyChoice(host,it)
        }
        HostOverrides(uiText("Dark Reader"),temporary,choices,{ choose(it,null) },{
            if (temporary) {
                prefs.privateBackgroundOnly = emptySet()
                prefs.privateDarkChoices = emptyMap()
            } else {
                prefs.backgroundOnlyHosts = "{}"
                prefs.darkOverrides = "{}"
            }
            model.engine.refreshAppearance()
        }) { name, _ ->
            Choice(uiText("Dark Reader"),selected(name),modes) { applyChoice(name,it) }
        }
        ThemeMode(theme,::set)
        Toggle(uiText("Keep sites’ own dark themes"),options.getBoolean("detectDarkTheme")) { commit(options.put("detectDarkTheme",it)) }
    }
    fun editProfile(profile: ThemeProfile?) {
        drafts.profile = profile?.let { ProfileEdit(it,host.takeUnless { temporary },prefs.darkOptions) }
    }
    val active = model.scheduleActive
    var evaluation by remember(active,url,prefs.darkOptions,prefs.darkEnabled,prefs.darkOverrides,choiceKey,revision) {
        mutableStateOf<JSONObject?>(null)
    }
    val match = options.themeMatch(evaluation?.optJSONObject("themeSource"))
    if (url.startsWith("https://")) Section("Current site") {
        val origin = httpsOrigin(url)
        Text(origin ?: host.orEmpty())
        var failed by remember(active,url,prefs.darkOptions,prefs.darkEnabled,prefs.darkOverrides,choiceKey,revision) { mutableStateOf(false) }
        LaunchedEffect(active,url,prefs.darkOptions,prefs.darkEnabled,prefs.darkOverrides,choiceKey,revision) {
            val result = withContext(Dispatchers.Default) {
                runCatching { AppearancePolicy.evaluate(context,prefs,url,temporary,includeThemeSource=true) }
            }
            evaluation = result.getOrNull()
            failed = result.isFailure
        }
        LaunchedEffect(action,evaluation,failed) {
            if (action == "dark-css" && (evaluation != null || failed)) {
                consume()
                val css = evaluation?.optString("stylesheet").orEmpty()
                when {
                    failed || temporary -> Toast.makeText(context,uiText("Could not evaluate this site for export."),Toast.LENGTH_LONG).show()
                    css.isBlank() -> Toast.makeText(context,uiText("No generated CSS for this page."),Toast.LENGTH_LONG).show()
                    else -> export(css)
                }
            }
        }
        if (evaluation == null) Note(if (failed) uiText("Could not evaluate this site.") else uiText("Checking site rules…"))
        evaluation?.let { decision ->
            if (decision.optString("engine") == "backgroundOnly") {
                Note(uiText("Background only") + " · " + uiText("Site colors kept"))
                if (!JSONObject(prefs.background).optBoolean("enabled")) Note(uiText("Choose a pattern"))
                return@let
            }
            val themeForSite = decision.getJSONObject("theme")
            val mode = if (themeForSite.getInt("mode")==0) uiText("Light") else uiText("Dark")
            val engineName = themeEngines[themeForSite.getString("engine")] ?: themeForSite.getString("engine")
            val reason = decision.getString("reason").replace('-',' ')
            val state = if (decision.getBoolean("enabled")) uiText("Recoloring requested") else uiText("Recoloring off")
            val kept = decision.optBoolean("shouldDetectDarkTheme") && model.engine.keptWebsiteTheme(model.activeTabId)
            if (kept) Note(uiText("Recoloring skipped · This page has its own dark theme"))
            else Note("$state · $reason")
            if (model.activeTab?.native == true && !options.getBoolean("enableForPDF") && decision.getBoolean("enabled")
                && model.engine.siteTheme(model.activeTabId) == null)
                Note(uiText("This rule excludes PDFs."))
            Note(uiText("%1 · %2 mode", engineName, mode))
            if (match == null) Note(uiText("Main theme selected"))
            else {
                Note(if (match.preset) uiText("Preset · %1", match.name) else uiText("Site profile · %1", match.index+1))
                Note(uiText("Matched pattern · %1", match.pattern))
                TextButton(onClick={ editProfile(ThemeProfile(options,match.preset,match.index)) }) {
                    Text(if (match.preset) uiText("Edit matching preset") else uiText("Edit matching site profile"))
                }
            }
            if (kept) Note(uiText("Choose Always on to use your Gribble theme on this site."))
            else if (decision.optBoolean("shouldDetectDarkTheme")) Note(uiText("The page’s own colors are also checked when it loads."))
            val css = decision.optString("stylesheet")
            if (css.isNotBlank()) {
                TextButton(onClick={export(css)}) { Text(uiText("Export generated policy CSS")) }
                Note(uiText("Includes generated rules and custom CSS. Dynamic page changes are excluded."))
            }
        }
        if (origin != null && !temporary) {
            Note(if (host != null && overrides.has(host)) uiText("Your manual choice takes priority. Select Use default above to follow the lists.")
                else uiText("Enabled sites still follow the global switch and schedule. Adding a site to one list removes it from the other."))
            for (enable in listOf(true,false)) {
                val present = origin in options.sitePatterns(if (enable) "enabledFor" else "disabledFor")
                val action = if (present) "Remove from" else "Add to"
                val list = if (enable) "enabled sites" else "disabled sites"
                TextButton(onClick={ commit(options.toggleSitePattern(origin,enable)) }) { Text(uiText(action) + " " + uiText(list)) }
            }
        }
    }
    if (url.startsWith("https://")) ElementSettings(model)
    Section("Light and color") {
        ThemeColors(theme,schemes,::set)
    }
    Section("Typography and CSS") {
        ThemeText(theme,drafts,{ key,value ->
            val updated = JSONObject(prefs.darkOptions)
            updated.getJSONObject("theme").put(key,value)
            publish(updated)
        },::set)
    }
    Section("Site rules") {
        Toggle(uiText("Enable by default"),options.getBoolean("enabledByDefault")) { commit(options.put("enabledByDefault",it)) }
        if (org.gribble.browser.BuildConfig.HAS_RENDERER) {
            Toggle(uiText("Recolor PDFs"),options.getBoolean("enableForPDF"),
                uiText("Apply Dark Reader to documents opened in Gribble’s built-in PDF viewer.")) {
                commit(options.put("enableForPDF",it))
            }
        }
        Toggle(uiText("Recolor local HTML"),options.getBoolean("enableForFilePages"),
            uiText("Apply Dark Reader to documents you choose with Open file. Requires JavaScript.")) {
            commit(options.put("enableForFilePages",it))
        }
        Note(uiText("One site pattern per line. Explicit site choices override these lists."))
        DarkTextField(drafts,"enabledFor",uiText("Always enable"),options.getJSONArray("enabledFor").text()) {
            publish(JSONObject(prefs.darkOptions).put("enabledFor",lines(it)))
        }
        DarkTextField(drafts,"disabledFor",uiText("Always disable"),options.getJSONArray("disabledFor").text()) {
            publish(JSONObject(prefs.darkOptions).put("disabledFor",lines(it)))
        }
    }
    ThemeProfiles(options,schemes,match,drafts.profile,prefs.darkOptions,::editProfile) { validated ->
        prefs.darkOptions = validated.toString()
        model.engine.refreshAppearance()
    }
    Section("Automation") {
        val schedule = options.getJSONObject("automation")
        val enabled = schedule.getBoolean("enabled")
        val source = schedule.getString("mode")
        Toggle(uiText("Enable scheduled appearance"),enabled,uiText("Pause without losing your schedule.")) {
            schedule.put("enabled",it)
            commit()
        }
        Choice(uiText("Schedule"),source,mapOf("none" to uiText("None"),"system" to uiText("System"),"time" to uiText("Time"),"location" to uiText("Sunset to sunrise"))) {
            schedule.put("mode",it)
            commit()
        }
        if (source == "none") {
            Note(uiText("Choose a schedule source to automate website appearance."))
        } else {
            Choice(uiText("Behavior"),schedule.getString("behavior"),mapOf("OnOff" to uiText("Turn on and off"),"Scheme" to uiText("Switch color mode"))) {
                schedule.put("behavior",it)
                commit()
            }
            Toggle(uiText("Match browser theme"),options.getBoolean("changeBrowserTheme")) { commit(options.put("changeBrowserTheme",it)) }
            if (source == "time") ScheduleTimes(options.getJSONObject("time")) { commit(options.put("time",it)) }
            if (!enabled) Note(uiText("Schedule paused. Your saved settings will apply when you enable it."))
            else model.scheduleActive?.let { active ->
                if (schedule.getString("behavior") == "OnOff") {
                    Note(if (active) uiText("Schedule currently turns recoloring on.") else uiText("Schedule currently turns recoloring off."))
                } else {
                    Note(if (active) uiText("Schedule currently selects dark mode.") else uiText("Schedule currently selects light mode."))
                    if (!prefs.darkEnabled) Note(uiText("Turn on Recolor websites to use this color schedule."))
                }
            }
        }
        SolarLocation(options.getJSONObject("location"),source == "location") { location ->
            commit(options.put("location",location))
        }
    }
    Section("Compatibility data") {
        LocalFixEditor(options,drafts) { validated ->
            prefs.darkOptions = validated.toString()
            model.engine.refreshAppearance()
        }
        Note(if (revision.isBlank()) uiText("Loading compatibility data…") else uiText("Six Dark Reader data files · %1", revision.take(12)))
        val lastSuccess = prefs.dataSuccess.toLongOrNull() ?: 0L
        if (lastSuccess > 0) {
            val formatted = java.text.DateFormat.getDateTimeInstance(java.text.DateFormat.MEDIUM,
                java.text.DateFormat.SHORT).format(java.util.Date(lastSuccess))
            Note(uiText("Last successful check · %1", formatted))
        }
        if (updates.status.isNotEmpty()) Note(updates.status)
        if (busy) LinearProgressIndicator(Modifier.fillMaxWidth())
        if (action == "dark-restore" || action == "dark-update") {
            val restore = action == "dark-restore"
            AlertDialog(onDismissRequest=consume,
                title={ Text(if (restore) uiText("Restore bundled compatibility data?") else uiText("Check for Dark Reader updates?")) },
                text={ Text(if (restore) uiText("Replace downloaded compatibility rules with the bundled files. Keep your own rules, profiles and colors.")
                    else uiText("Contact GitHub for Dark Reader site fixes. Your site list stays on this device.")) },
                dismissButton={ TextButton(onClick=consume) { Text(uiText("Cancel")) } },
                confirmButton={ TextButton(enabled=!busy,onClick={ consume(); if (restore) updates.restore() else updates.check() }) {
                    Text(if (restore) uiText("Restore") else uiText("Check now"))
                } })
        }
        Note(uiText("Updates contact GitHub for Dark Reader compatibility rules. Your site list stays on this device."))
        Toggle(uiText("Check compatibility data automatically"),prefs.allowDataChecks) { prefs.allowDataChecks = it }
        if (prefs.allowDataChecks && !prefs.automaticConnections) Note(uiText("Automatic checks are paused in Privacy and security."))
        if (prefs.allowDataChecks) {
            val scheduleUpdates = options.getJSONObject("updates")
            Note(uiText("Use 0 for hourly checks (default) or 1–30 for days. Requires background networking."))
            Range(uiText("Minimum interval"),scheduleUpdates.getDouble("intervalDays"),0.0,30.0,unit=uiText(" days"),default=0.0,whole=true) {
                scheduleUpdates.put("intervalDays",it.toInt()); commit()
            }
        }
        TextButton(enabled=!busy,onClick=updates::check) { Text(if (busy) uiText("Loading…") else uiText("Check for updates")) }
        TextButton(enabled=!busy && revision.isNotBlank() && revision!="Bundled",onClick=updates::restore) { Text(uiText("Restore bundled data")) }
    }
    DarkFiles(model,action,consume)
    if (error.isNotEmpty()) LaunchedEffect(error) {
        Toast.makeText(context,error,Toast.LENGTH_LONG).show()
        error = ""
    }
}
