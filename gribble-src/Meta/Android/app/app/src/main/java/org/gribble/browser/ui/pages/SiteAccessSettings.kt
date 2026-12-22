package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import android.content.pm.PackageManager
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.ui.Modifier
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.platform.LocalContext
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel

@Composable
internal fun SiteAccessSettings(model: BrowserModel) {
    val settings=model.settings
    val all=settings.decisions()
    val current=model.activeTab?.takeUnless { it.isPrivate }?.url?.let(::httpsOrigin)
    var editing by remember { mutableStateOf<String?>(null) }
    var forget by remember { mutableStateOf<String?>(null) }
    fun refresh() = model.engine.updateViews()
    Section("Site access") {
        Note(uiText("Ask before sharing with a website, or block access for every site. Blocking overrides saved choices."))
        Sensor.entries.forEach { sensor ->
            Choice(sensor.title,if (sensor.blocked(settings)) "block" else "ask",
                mapOf("ask" to uiText("Ask"),"block" to uiText("Block"))) { sensor.setBlocked(settings,it == "block") }
        }
        Choice(uiText("Autoplay"),settings.autoplayPolicy,mediaPolicies) {
            settings.autoplayPolicy=it
            refresh()
        }
        Note(uiText("Block audio lets muted video start. Reload open pages after changes."))
        if (!settings.javaScriptEnabled || !supportsMediaGuard())
            Note(uiText("In WebView tabs, muted video can still start under Block audio and video. Full blocking requires JavaScript and a WebView with document-start support."))
    }
    Section("Site exceptions") {
        Note(uiText("Choices apply to future requests for one HTTPS site and port. Close a tab to end active camera, location or microphone use."))
        var address by remember { mutableStateOf("") }
        val origin=siteOrigin(address)
        Field(uiText("Site address"),address) { address=it }
        if (address.isNotBlank()) Note(origin ?: uiText("Enter an HTTPS website, such as example.com."))
        Row {
            Button(enabled=origin!=null,onClick={editing=origin}) {
                Text(if (origin!=null && all.has(origin)) uiText("Edit site") else uiText("Add site"))
            }
            if (current!=null) TextButton(onClick={address=current; editing=current}) { Text(uiText("Current site")) }
        }
        if (all.length()==0) Note(uiText("No saved exceptions."))
        else {
            var filter by remember { mutableStateOf("") }
            if (all.length()>3) Field(uiText("Filter saved sites"),filter) { filter=it } else LaunchedEffect(Unit) { filter="" }
            val sites=all.keys().asSequence().filter { it.contains(filter.trim(),true) }.sorted().toList()
            if (sites.isEmpty()) Note(uiText("No matching sites."))
            for (site in sites) key(site) {
                val choices=all.getJSONObject(site)
                HorizontalDivider()
                Text(site,color=org.gribble.browser.design.Design.chrome().text)
                for (sensor in Sensor.entries) if (choices.has(sensor.name)) {
                    val value=if (choices.getString(sensor.name)=="allow") uiText("Allow") else uiText("Block")
                    Note(sensor.title+" · "+value+if (sensor.blocked(settings)) uiText(" (blocked globally)") else "")
                }
                if (choices.has(MEDIA)) Note(uiText("Autoplay · ")+mediaPolicies[choices.getString(MEDIA)])
                Row {
                    TextButton(onClick={editing=site}) { Text(uiText("Edit")) }
                    TextButton(onClick={forget=site}) { Text(uiText("Forget")) }
                }
            }
            TextButton(onClick={forget=""}) { Text(uiText("Forget all site choices")) }
        }
        editing?.let { site ->
            SiteEditor(settings,site,{editing=null}) { changes ->
                settings.saveSite(site,changes)
                refresh()
                editing=null
                address=""
            }
        }
        forget?.let { site ->
            AlertDialog(onDismissRequest={forget=null},
                title={Text(if (site.isBlank()) uiText("Forget all site choices?") else uiText("Forget site choices?"))},
                text={Column(Modifier.verticalScroll(rememberScrollState())) {
                    if (site.isNotBlank()) Text(site)
                    Text(uiText("The affected sites will use the default permissions and autoplay policy."))
                }},
                confirmButton={TextButton(onClick={
                    if (site.isBlank()) settings.siteDecisions="{}"
                    else { all.remove(site); settings.siteDecisions=all.toString() }
                    refresh()
                    forget=null
                }) { Text(uiText("Forget")) }},
                dismissButton={TextButton(onClick={forget=null}) { Text(uiText("Cancel")) }})
        }
    }
}

@Composable
private fun SiteEditor(settings: UserSettings, site: String, close: ()->Unit, save: (Map<String,String>)->Unit) {
    val existing=settings.decisions().optJSONObject(site)
    val names=Sensor.entries.map { it.name }+MEDIA
    val initial=names.associateWith { existing?.optString(it,"ask") ?: "ask" }
    var draft by remember(site) { mutableStateOf(initial) }
    AlertDialog(onDismissRequest=close,title={Text(uiText("Site exceptions"))},text={
        Column(Modifier.verticalScroll(rememberScrollState())) {
            Text(site)
            Note(uiText("Android permission is still required. No-history tabs ignore saved sensor grants."))
            for (sensor in Sensor.entries) {
                Choice(sensor.title,draft.getValue(sensor.name),mapOf("ask" to uiText("Use default"),"allow" to uiText("Allow"),"block" to uiText("Block"))) {
                    draft=draft+(sensor.name to it)
                }
                if (sensor.blocked(settings)) Note(uiText("Blocked for all sites"))
            }
            Choice(uiText("Autoplay"),draft.getValue(MEDIA),mapOf("ask" to uiText("Use default"))+mediaPolicies) {
                draft=draft+(MEDIA to it)
            }
        }
    },confirmButton={TextButton(enabled=draft!=initial,onClick={save(draft)}) { Text(uiText("Save")) }},
        dismissButton={TextButton(onClick=close) { Text(uiText("Cancel")) }})
}

@Composable
internal fun SiteAccessPrompt(model: BrowserModel) {
    val access = model.engine.access
    val settings = model.settings
    val context = LocalContext.current
    var waiting by remember { mutableStateOf<SiteAccess.Request?>(null) }
    var persist by remember { mutableStateOf(false) }
    fun missing(request: SiteAccess.Request) = request.sensors.map { it.androidPermission }
        .filter { context.checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
    val launcher = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        val current = waiting
        waiting = null
        if (current != null) {
            val granted = missing(current).isEmpty()
            access.finish(current,granted,persist && granted,settings)
            if (!granted && current.valid()) android.widget.Toast.makeText(context,
                uiText("Access denied. Check Gribble permissions in Android settings."),android.widget.Toast.LENGTH_LONG).show()
        }
    }
    val request = access.pending ?: return
    val policy = settings.policy(request.origin,request.sensors,request.privateTab)
    if (waiting === request) return
    if (waiting != null || policy == "block" || (policy == "allow" && missing(request).isEmpty())) {
        LaunchedEffect(request,policy) { access.finish(request,waiting == null && policy == "allow") }
        return
    }
    var save by remember(request) { mutableStateOf(false) }
    AlertDialog(onDismissRequest={access.finish(request,false)},
        title={Text(uiText("Allow site access?"))},
        text={
            androidx.compose.foundation.layout.Column {
                Text(request.origin)
                Text(request.sensors.joinToString(" · ") { it.title })
                if (!request.privateTab) Row(verticalAlignment=Alignment.CenterVertically) {
                    Checkbox(checked=save,onCheckedChange={save=it})
                    Text(uiText("Remember for this site"))
                }
            }
        },
        dismissButton={TextButton(onClick={access.finish(request,false,save,settings)}) { Text(uiText("Block")) }},
        confirmButton={TextButton(onClick={
            val permissions = missing(request)
            if (!request.valid()) access.finish(request,false)
            else if (permissions.isEmpty()) access.finish(request,true,save,settings)
            else {
                persist=save
                waiting=request
                launcher.launch(permissions.toTypedArray())
            }
        }) { Text(uiText("Allow")) }})
}
