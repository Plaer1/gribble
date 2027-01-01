package org.gribble.browser.ui.pages

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.Settings
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.downloads.DownloadSettings
import org.gribble.browser.downloads.TorrentBridge
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.uiText
import org.json.JSONObject

internal val BrowserModel.privateDownloads get() = activeTab?.isPrivate ?: privateSession

internal fun folderLabel(value: String): String = if (value.isEmpty()) uiText("Android Downloads")
    else runCatching { DocumentsContract.getTreeDocumentId(Uri.parse(value)) }.getOrDefault(uiText("Unavailable folder"))

private fun Context.launchSettings(intent: Intent) {
    runCatching { startActivity(intent) }.onFailure {
        Toast.makeText(this,uiText("No app can open that location."),Toast.LENGTH_SHORT).show()
    }
}

internal fun Context.openDownloadsFolder(directory: String) {
    if (directory.isEmpty()) launchSettings(Intent(android.app.DownloadManager.ACTION_VIEW_DOWNLOADS))
    else {
        val tree = Uri.parse(directory)
        val doc = DocumentsContract.buildDocumentUriUsingTree(tree,DocumentsContract.getTreeDocumentId(tree))
        launchSettings(Intent(Intent.ACTION_VIEW).setDataAndType(doc,DocumentsContract.Document.MIME_TYPE_DIR)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))
    }
}

@Composable
internal fun DownloadFolder(label: String, directory: String, privateSession: Boolean,
                            emptyLabel: String = uiText("Android Downloads"), change: (String) -> Unit) {
    val context = LocalContext.current
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            val flags = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            runCatching {
                require(uri.scheme == "content" && DocumentsContract.isTreeUri(uri) && uri.toString().length <= 4096)
                if (!privateSession) context.contentResolver.takePersistableUriPermission(uri,flags)
                change(uri.toString())
            }.onFailure { Toast.makeText(context,uiText("Choose a writable folder."),Toast.LENGTH_LONG).show() }
        }
    }
    Column {
        Text(label)
        Note(if (directory.isBlank()) emptyLabel else folderLabel(directory))
        Row(verticalAlignment = Alignment.CenterVertically) {
            TextButton(onClick = { picker.launch(directory.takeIf(String::isNotBlank)?.let(Uri::parse)) }) {
                Text(uiText("Choose folder"))
            }
            if (directory.isNotEmpty()) {
                TextButton(onClick = { context.openDownloadsFolder(directory) }) { Text(uiText("Open")) }
                TextButton(onClick = { change("") }) { Text(uiText("Reset")) }
            }
        }
    }
}

@Composable
internal fun DownloadSettingsPanel(model: BrowserModel) {
    val context = LocalContext.current
    val privateMode = model.privateDownloads
    var prefs by remember(privateMode) { mutableStateOf(DownloadSettings.read(context,privateMode)) }
    fun reload() { prefs = DownloadSettings.read(context,privateMode) }
    fun set(key: String, value: Any) {
        runCatching { DownloadSettings.set(context,privateMode,key,value) }
            .onFailure { Toast.makeText(context,uiText("Check the value and try again."),Toast.LENGTH_LONG).show() }
        reload()
    }
    @Composable fun flag(key: String, label: String, hint: String = "") {
        Toggle(uiText(label),prefs.getBoolean(key),uiText(hint)) { set(key,it) }
    }
    @Composable fun number(key: String, label: String, unit: String = "") {
        val (default,range) = DownloadSettings.numbers.getValue(key)
        Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
            Text(uiText(label),Modifier.weight(1f))
            DarkNumber(uiText(label),prefs.getDouble(key),range.first.toDouble(),range.last.toDouble(),
                unit,default.toDouble(),true) { set(key,it.toInt()) }
        }
    }
    if (privateMode) Note(uiText("No-history settings last until the last no-history tab closes. Saved files remain."))
    Section("Saving files") {
        val directory = prefs.getString("saveDirectory")
        DownloadFolder(uiText("Default folder"),directory,privateMode) { set("saveDirectory",it) }
        if (directory.isEmpty()) TextButton(onClick={ context.openDownloadsFolder("") }) { Text(uiText("Open system Downloads")) }
        flag("askWhereToSave","Ask where to save","Torrent transfers always require confirmation.")
        flag("rememberDirectory","Remember the last folder")
        Editor(uiText("File name mask"),prefs.getString("mask")) { set("mask",it) }
        Note(uiText("Use *name* and *ext*. Existing files are kept. Android creates a unique name."))
    }
    Section("Download queue") {
        number("globalLimit","Active downloads")
        number("perHostLimit","Active per host")
        val limits = prefs.getJSONObject("hostLimits")
        for (host in limits.keys().asSequence().sorted()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("$host · "+limits.getInt(host),Modifier.weight(1f))
                TextButton(onClick={ set("hostLimits", JSONObject(limits.toString()).apply { remove(host) }) }) {
                    Text(uiText("Remove"))
                }
            }
        }
        var host by remember(privateMode) { mutableStateOf("") }
        var limit by remember { mutableIntStateOf(2) }
        Field(uiText("Host override"),host) { host=it.trim().lowercase().take(253) }
        if (host.isNotEmpty()) {
            Range(uiText("Active for this host"),limit.toDouble(),1.0,8.0) { limit=it.toInt() }
            TextButton(onClick={
                set("hostLimits",JSONObject(limits.toString()).put(host,limit))
                host=""
            }) { Text(uiText("Apply")) }
        }
        number("retryCount","Retries")
        number("retryDelayMs","Initial retry delay"," ms")
        flag("startPaused","Start new downloads paused")
        flag("openManagerOnQueue","Open Downloads after adding files")
        flag("showURL","Show source addresses")
        flag("completionNotifications","Completion notifications")
        if (prefs.getBoolean("completionNotifications")) flag("soundNotifications","Play a sound")
        if (android.os.Build.VERSION.SDK_INT >= 33) {
            val permission = android.Manifest.permission.POST_NOTIFICATIONS
            fun granted() = context.checkSelfPermission(permission) == android.content.pm.PackageManager.PERMISSION_GRANTED
            var allowed by remember { mutableStateOf(granted()) }
            androidx.lifecycle.compose.LifecycleResumeEffect(context) {
                allowed = granted()
                onPauseOrDispose {}
            }
            val request = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { allowed = it }
            if (!allowed) TextButton(onClick={ request.launch(permission) }) {
                Text(uiText("Allow download notifications"))
            }
        }
        TextButton(onClick = {
            context.launchSettings(Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                .putExtra(Settings.EXTRA_APP_PACKAGE,context.packageName))
        }) { Text(uiText("Android notification settings")) }
    }
    Section("Network and battery") {
        flag("wifiOnly","Use Wi-Fi only")
        flag("allowMetered","Allow metered networks")
        flag("allowRoaming","Allow roaming")
        flag("chargingOnly","Only transfer while charging")
        Note(uiText("These limits apply to managed transfers. Android controls existing system downloads."))
    }
    Section("Torrents") {
        flag("torrentEnabled","Handle magnets and torrent files","A link opens a review first. It never starts sharing automatically.")
        TextButton(onClick={ context.launchSettings(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,Uri.parse("package:"+context.packageName))) }) {
            Text(uiText("Android app defaults"))
        }
        if (!TorrentBridge.available) Note(uiText("Torrent support is unavailable in this build."))
        else if (prefs.getBoolean("torrentEnabled")) {
            DownloadFolder(uiText("Torrent folder"),prefs.getString("torrentDirectory"),privateMode,
                uiText("Use default folder")) { set("torrentDirectory",it) }
            flag("torrentStartPaused","Start torrents paused")
            if (!privateMode) flag("torrentResume","Resume torrents on startup")
            number("torrentActive","Active torrents")
            number("torrentPeers","Peers per torrent")
            number("torrentDownloadKiB","Download limit"," KiB/s")
            Note(uiText("A limit of 0 means unlimited. Files are verified before export. Peers can see your IP address."))
            flag("torrentUpload","Allow uploads to peers","Share downloaded pieces while downloading.")
            if (prefs.getBoolean("torrentUpload")) {
                number("torrentUploadKiB","Upload limit"," KiB/s")
                flag("torrentSeed","Continue uploading after completion")
                if (prefs.getBoolean("torrentSeed")) {
                    Row(verticalAlignment=Alignment.CenterVertically) {
                        Text(uiText("Stop at ratio"),Modifier.weight(1f))
                        DarkNumber(uiText("Stop at ratio"),prefs.getDouble("torrentRatio"),0.0,1000.0,"",1.0,false) {
                            set("torrentRatio",it)
                        }
                    }
                    number("torrentMinutes","Maximum seeding time"," min")
                    Note(uiText("Seeding stops at the first limit reached. Zero disables a limit. Set both to zero to stop manually."))
                }
            }
        }
    }
    if (TorrentBridge.available && prefs.getBoolean("torrentEnabled")) Section("Torrent connections") {
        flag("torrentTrackers","Contact trackers")
        flag("torrentDHT","Distributed hash table (DHT)")
        flag("torrentLSD","Local peer discovery")
        flag("torrentPEX","Peer exchange")
        flag("torrentIPv4Only","IPv4 only")
        number("torrentPort","Incoming port")
        Note(uiText("Port 0 disables incoming connections. TCP is required. This build has no uTP, port mapping, proxy or interface binding."))
    }
    Section("Download settings") {
        if (!privateMode) DownloadSettingsBackup { reload() }
        var confirm by remember(privateMode) { mutableStateOf(false) }
        TextButton(onClick={ confirm=true }) { Text(uiText("Reset download settings")) }
        if (confirm) AlertDialog(onDismissRequest={confirm=false},title={Text(uiText("Reset download settings?"))},
            text={Text(uiText("Saved files and history will be kept."))},
            confirmButton={ TextButton(onClick={ DownloadSettings.reset(context,privateMode); reload(); confirm=false }) { Text(uiText("Reset")) } },
            dismissButton={ TextButton(onClick={confirm=false}) { Text(uiText("Cancel")) } })
    }
}

@Composable
private fun DownloadSettingsBackup(reload: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var pending by remember { mutableStateOf<JSONObject?>(null) }
    fun message(text: String) = Toast.makeText(context,uiText(text),Toast.LENGTH_LONG).show()
    val save = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) scope.launch {
            runCatching { withContext(Dispatchers.IO) {
                checkNotNull(context.contentResolver.openOutputStream(uri,"wt")).bufferedWriter().use {
                    it.write(DownloadSettings.export(context))
                }
            } }.onSuccess { message("Settings exported.") }.onFailure { message("Could not export settings.") }
        }
    }
    val load = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) scope.launch {
            runCatching { withContext(Dispatchers.IO) {
                val bytes = checkNotNull(context.contentResolver.openInputStream(uri)).use { it.readNBytes(65537) }
                require(bytes.size <= 65536)
                DownloadSettings.previewImport(bytes.decodeToString(throwOnInvalidSequence=true))
            } }.onSuccess { pending=it }.onFailure { message("Invalid settings file.") }
        }
    }
    Note(uiText("Backups exclude folders, host overrides, upload permission and other sensitive options."))
    Row {
        TextButton(onClick={load.launch(arrayOf("application/json","text/plain"))}) { Text(uiText("Import")) }
        TextButton(onClick={save.launch("gribble-downloads.json")}) { Text(uiText("Export")) }
    }
    pending?.let { patch ->
        AlertDialog(onDismissRequest={pending=null}, title={Text(uiText("Apply these settings?"))},
            text={ Text(patch.toString(2),Modifier.verticalScroll(rememberScrollState())) },
            confirmButton={TextButton(onClick={DownloadSettings.applyImport(context,patch);reload();pending=null}) {Text(uiText("Apply"))}},
            dismissButton={TextButton(onClick={pending=null}) {Text(uiText("Cancel"))}})
    }
}
