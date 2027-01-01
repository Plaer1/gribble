package org.gribble.browser.ui.pages

import android.content.Context
import android.content.ComponentName
import android.content.Intent
import android.net.Uri
import android.text.format.Formatter
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.*
import org.gribble.browser.downloads.DownloadQueue
import org.gribble.browser.downloads.DownloadSettings
import org.gribble.browser.downloads.TorrentBridge
import org.gribble.browser.downloads.parseMagnet
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.gribble.browser.uiText
import org.json.JSONObject

internal fun Context.downloadSize(bytes: Long) = Formatter.formatShortFileSize(this,bytes)

private data class TorrentFile(val index: Int, val path: String, val size: Long)

private fun JSONObject.torrentFiles(): List<TorrentFile> {
    val array = getJSONArray("files")
    require(array.length() in 1..100000)
    var total = 0L
    return List(array.length()) {
        val item = array.getJSONObject(it)
        TorrentFile(item.getInt("index"),item.getString("path"),item.getLong("size")).also { file ->
            require(file.index >= 0 && file.size >= 0)
            total = Math.addExact(total,file.size)
        }
    }.also { files -> require(files.map { it.index }.toSet().size == files.size) }
}

private fun Context.openExternalTorrent(source: String) {
    val uri = Uri.parse(source)
    val view = Intent(Intent.ACTION_VIEW)
    if (uri.scheme=="content") {
        view.setDataAndType(uri,"application/x-bittorrent")
        view.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    } else {
        view.data=uri.normalizeScheme()
    }
    val chooser = Intent.createChooser(view,uiText("Open with"))
    chooser.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS,arrayOf(ComponentName(this,org.gribble.browser.MainActivity::class.java)))
    startActivity(chooser)
}

@Composable
internal fun TorrentConsent(model: BrowserModel, source: String, dismiss: () -> Unit) {
    val context = LocalContext.current
    val privateSession = remember(source) { model.privateDownloads }
    val prefs = remember(source) { DownloadSettings.read(context,privateSession) }
    val magnet = remember(source) { parseMagnet(source) }
    val invalid = when {
        !prefs.getBoolean("torrentEnabled") -> "Turn on torrent handling in Downloads settings to open this item."
        !TorrentBridge.available -> "Torrent support is unavailable in this build."
        magnet == null && !source.startsWith("content://") -> "Invalid magnet link."
        else -> null
    }
    val queue = remember(source) { DownloadQueue.get(context,privateSession) }
    val scope = rememberCoroutineScope()
    var resolving by remember(source) { mutableStateOf(false) }
    var adding by remember(source) { mutableStateOf(false) }
    var metadata by remember(source) { mutableStateOf<JSONObject?>(null) }
    var files by remember(source) { mutableStateOf(emptyList<TorrentFile>()) }
    var selected by remember(source) { mutableStateOf(emptySet<Int>()) }
    var error by remember(source) { mutableStateOf(invalid) }
    var paused by remember(source) { mutableStateOf(prefs.getBoolean("torrentStartPaused")) }
    var folder by remember(source) { mutableStateOf(prefs.getString("torrentDirectory").ifBlank { prefs.getString("saveDirectory") }) }
    var token by remember(source) { mutableStateOf<String?>(null) }

    // Closing the dialog, changing privacy scope or leaving the activity tears down metadata peers.
    LaunchedEffect(privateSession,model.privateDownloads) {
        if (privateSession != model.privateDownloads) dismiss()
    }
    LaunchedEffect(source,resolving) {
        if (!resolving) return@LaunchedEffect
        try {
            val id = queue.preview(source)
            token = id
            ensureActive()
            val ready = withTimeoutOrNull(120_000) {
                var status = queue.status(id)
                while (status.optString("state") == "resolving") {
                    delay(400)
                    status = queue.status(id)
                }
                status
            }
            when (ready?.optString("state")) {
                "ready" -> {
                    val list = ready.torrentFiles()
                    files = list
                    selected = list.mapTo(mutableSetOf()) { it.index }
                    metadata = ready
                }
                null -> error = "Torrent metadata timed out."
                else -> error = "Unable to verify this torrent. Check the source and connection."
            }
            if (metadata != null) awaitCancellation()
        } catch (cancel: CancellationException) {
            throw cancel
        } catch (_: Exception) {
            error = "Could not read this torrent. Check its format, permissions and connection."
        } finally {
            token?.let { queue.discard(it) }
        }
    }

    val total = remember(files,selected) { files.filter { it.index in selected }.sumOf { it.size } }
    val meta = metadata
    val uploads = prefs.getBoolean("torrentUpload")
    val privacy = if (uploads) "Peers can see your IP address. Uploading downloaded pieces is enabled."
        else "Peers can see your IP address. Uploading downloaded pieces is off."
    val close = { if (!adding) dismiss() }
    AlertDialog(onDismissRequest=close,
        title={ Text(uiText(if (meta != null) "Choose files" else if (magnet != null) "Open magnet link?" else "Open torrent?")) },
        text={
            LazyColumn(Modifier.fillMaxWidth().heightIn(max=480.dp),verticalArrangement=Arrangement.spacedBy(8.dp)) {
                val problem = error
                if (problem != null) item {
                    Text(uiText(problem),color=MaterialTheme.colorScheme.error)
                    if (!prefs.getBoolean("torrentEnabled")) TextButton(onClick={ dismiss(); model.showSettings("downloads") }) {
                        Text(uiText("Download settings"))
                    }
                } else if (meta == null) {
                    item {
                        if (magnet != null) {
                            magnet.name?.let { Text(it) }
                            magnet.hashes.forEach { Text(it,style=MaterialTheme.typography.bodySmall) }
                            if (magnet.hosts.isNotEmpty()) Note(uiText("Tracker hosts") + " · " + magnet.hosts.joinToString())
                            Text(uiText("Resolve contacts the network to fetch file names and sizes. You can review them before downloading."))
                        } else {
                            Text(uiText("Read the selected torrent file locally to review its contents."))
                            Note(Uri.parse(source).authority.orEmpty())
                        }
                        Note(uiText(privacy))
                        if (resolving) LinearProgressIndicator(Modifier.fillMaxWidth())
                    }
                } else {
                    item {
                        Text(meta.optString("name"),style=MaterialTheme.typography.titleMedium)
                        Note(meta.optString("protocol")+" · "+context.downloadSize(total))
                        for (key in listOf("v1","v2")) meta.optString(key).takeIf { it.isNotBlank() }?.let { Note("$key · $it") }
                        Note(uiText("Free on device · %1",context.downloadSize(context.filesDir.usableSpace)))
                        DownloadFolder(uiText("Save to"),folder,privateSession) { folder=it }
                        Toggle(uiText("Start paused"),paused) { paused=it }
                        Note(uiText("Files are verified in app storage before export. Existing files are kept."))
                        Note(uiText(privacy))
                        if (prefs.getBoolean("torrentSeed")) {
                            val ratio = prefs.getDouble("torrentRatio")
                            val minutes = prefs.getInt("torrentMinutes")
                            Note(when {
                                minutes == 0 && ratio == 0.0 -> uiText("Sharing continues after completion until you stop it or Android ends the transfer.")
                                minutes == 0 -> uiText("Sharing stops at a ratio of %1.", ratio.toString())
                                ratio == 0.0 -> uiText("Sharing stops after %1 minutes of seeding.", minutes.toString())
                                else -> uiText("Sharing stops at a ratio of %1 or after %2 minutes of seeding, whichever comes first.", ratio.toString(), minutes.toString())
                            })
                        }
                        Row(verticalAlignment=Alignment.CenterVertically) {
                            Text("${selected.size} / ${files.size}",Modifier.weight(1f))
                            TextButton(onClick={ selected=if (selected.size==files.size) emptySet() else files.mapTo(mutableSetOf()) { it.index } }) {
                                Text(uiText(if (selected.size==files.size) "Select none" else "Select all"))
                            }
                        }
                    }
                    items(files,key={it.index}) { file ->
                        val checked = file.index in selected
                        Row(Modifier.fillMaxWidth().heightIn(min=48.dp).toggleable(checked,role=Role.Checkbox,
                            onValueChange={ selected=if (it) selected+file.index else selected-file.index }),
                            verticalAlignment=Alignment.CenterVertically) {
                            Checkbox(checked,null)
                            Column(Modifier.padding(start=8.dp)) {
                                Text(file.path)
                                Note(context.downloadSize(file.size))
                            }
                        }
                    }
                }
                if (!resolving && (magnet != null || source.startsWith("content://"))) item {
                    TextButton(onClick={
                        runCatching { context.openExternalTorrent(source) }.onSuccess { dismiss() }
                            .onFailure { error="Could not open this item in another app." }
                    }) { Text(uiText("Open in another app")) }
                }
            }
        },
        dismissButton={ TextButton(onClick=close,enabled=!adding) { Text(uiText(if (error == null) "Cancel" else "Close")) } },
        confirmButton={
            if (error == null && !resolving) Button(onClick={ resolving=true }) {
                Text(uiText(if (magnet != null) "Resolve" else "Review"))
            }
            if (error == null && meta != null) Button(enabled=!adding && selected.isNotEmpty(),onClick={
                adding=true
                scope.launch {
                    try {
                        queue.enqueueTorrent(checkNotNull(token),selected.sorted(),folder,paused)
                        token=null
                        if (prefs.getBoolean("rememberDirectory")) DownloadSettings.set(context,privateSession,"torrentDirectory",folder)
                        dismiss()
                        if (prefs.getBoolean("openManagerOnQueue")) model.open(ChromePage.Downloads)
                    } catch (cancel: CancellationException) {
                        throw cancel
                    } catch (_: Exception) {
                        error = "Could not add this torrent. Check for duplicates, free space and folder access."
                        adding=false
                    }
                }
            }) { Text(uiText(if (paused) "Queue" else "Download")) }
        })
}
