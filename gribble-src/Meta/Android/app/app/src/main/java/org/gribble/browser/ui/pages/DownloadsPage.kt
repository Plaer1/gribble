package org.gribble.browser.ui.pages

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.LifecycleResumeEffect
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.design.Design
import org.gribble.browser.downloads.DownloadQueue
import org.gribble.browser.downloads.DownloadRow
import org.gribble.browser.downloads.DownloadSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.gribble.browser.uiText

private val activeStates = setOf("queued","resolving","checking","running","seeding","exporting")
private val commandNames = linkedMapOf("pause" to "Pause","resume" to "Resume","forceStart" to "Start now",
    "retry" to "Retry","up" to "Move up","down" to "Move down","cancel" to "Cancel","remove" to "Remove from list")

private fun DownloadRow.statusText(context: Context): String {
    val status = when (state) {
        "queued" -> "Waiting"
        "checking" -> "Verifying"
        "resolving" -> "Resolving"
        "running" -> "Downloading"
        "paused" -> "Paused"
        "seeding" -> "Seeding"
        "exporting" -> "Saving"
        "complete" -> "Completed"
        "canceled" -> "Canceled"
        else -> "Failed"
    }
    return buildString {
        append(uiText(status))
        if (protocol.isNotEmpty()) append(" · ").append(protocol)
        append(" · ").append(context.downloadSize(bytes))
        if (total > 0 && state != "complete") append(" / ").append(context.downloadSize(total))
        if (state in activeStates && bytesPerSecond > 0) {
            append(" · ↓ ").append(context.downloadSize(bytesPerSecond)).append("/s")
            if (total > bytes) {
                val seconds = (total-bytes)/bytesPerSecond
                append(" · ").append(if (seconds>=60) uiText("%1 min left",seconds/60) else uiText("%1 s left",seconds))
            }
        }
    }
}

private val DownloadRow.sourceLabel: String
    get() = if (url.startsWith("https://",true)) runCatching {
        val source = java.net.URI(url)
        java.net.URI("https",null,source.host,source.port,source.path,null,null).toString()
    }.getOrDefault("") else ""

private suspend fun Context.openRow(model: BrowserModel, row: DownloadRow) {
    val uri = Uri.parse(row.uri)
    if (uri.scheme != "content") {
        openDownloadsFolder(row.destination.takeIf { it.startsWith("content://") }.orEmpty())
        return
    }
    runCatching {
        val mime = withContext(Dispatchers.IO) { contentResolver.getType(uri) }
        if (row.name.endsWith(".torrent",true) || mime == "application/x-bittorrent") {
            model.offerTorrent(uri.toString())
        } else {
            val intent = Intent(Intent.ACTION_VIEW).setDataAndType(uri,mime ?: "*/*")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            startActivity(intent)
        }
    }.onFailure {
        if (it is kotlinx.coroutines.CancellationException) throw it
        Toast.makeText(this,uiText("Could not open this file."),Toast.LENGTH_SHORT).show()
    }
}

@Composable
internal fun DownloadsPage(model: BrowserModel) {
    val chrome = Design.chrome()
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val privateSession = model.privateDownloads
    val queue = remember(privateSession) { DownloadQueue.get(context,privateSession) }
    val prefs = remember(privateSession) { DownloadSettings.read(context,privateSession) }
    val rows by queue.rows.collectAsState()
    LifecycleResumeEffect(queue) { queue.refresh(); onPauseOrDispose {} }
    var query by remember(queue) { mutableStateOf("") }
    var filter by remember(queue) { mutableStateOf("All") }
    var adding by remember(queue) { mutableStateOf(false) }
    var selected by remember(queue) { mutableStateOf(emptySet<String>()) }
    var confirm by remember(queue) { mutableStateOf<Pair<String,List<String>>?>(null) }
    val visible = rows.filter { row ->
        (row.name.contains(query,true) || (prefs.getBoolean("showURL") && row.sourceLabel.contains(query,true))) &&
            when (filter) {
                "Active" -> row.state in activeStates
                "Paused" -> row.state=="paused"
                "Completed" -> row.state=="complete"
                "Failed" -> row.state=="failed" || row.state=="canceled"
                "Torrents" -> row.kind=="torrent"
                else -> true
            }
    }
    val chosen = visible.filter { it.id in selected }
    fun run(command: String, ids: List<String>) {
        ids.forEach { queue.action(it,command) }
        selected=emptySet()
    }
    fun dispatch(command: String, targets: List<DownloadRow>) {
        val ids=targets.filter { command in it.actions }.map { it.id }
        if (command in listOf("cancel","remove")) confirm=command to ids else run(command,ids)
    }
    if (adding) NewDownloads(model,queue,privateSession) { adding=false }
    confirm?.let { (command,ids) ->
        AlertDialog(onDismissRequest={confirm=null},
            title={Text(uiText(commandNames.getValue(command))+" ("+ids.size+")")},
            text={Text(uiText("Saved files are kept. Partial transfers may need to start over."))},
            confirmButton={TextButton(onClick={ confirm=null; run(command,ids) }) {Text(uiText("Confirm"))}},
            dismissButton={TextButton(onClick={confirm=null}) {Text(uiText("Back"))}})
    }
    PageScaffold(uiText(if (privateSession) "Private Downloads" else "Downloads"), {
        if (chosen.isNotEmpty()) selected=emptySet() else model.closePage()
    },model,actions={
        IconButton(onClick={ adding=true }) { Icon(Icons.Default.Add,uiText("New downloads"),tint=chrome.accent) }
        IconButton(onClick={ context.openDownloadsFolder(prefs.getString("saveDirectory")) }) {
            Icon(Icons.Default.FolderOpen,uiText("Open download folder"),tint=chrome.icon)
        }
        IconButton(onClick={ model.showSettings("downloads") }) {
            Icon(Icons.Default.Settings,uiText("Download settings"),tint=chrome.icon)
        }
    }) {
        Column(Modifier.fillMaxSize().background(chrome.page)) {
            Row(Modifier.fillMaxWidth().padding(horizontal=12.dp,vertical=4.dp),verticalAlignment=Alignment.CenterVertically) {
                OutlinedTextField(query,{ query=it; selected=emptySet() },Modifier.weight(1f),singleLine=true,
                    placeholder={ Text(uiText("Search downloads")) })
                IconButton(onClick=queue::refresh) { Icon(Icons.Default.Refresh,uiText("Refresh"),tint=chrome.icon) }
            }
            Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal=12.dp),
                horizontalArrangement=Arrangement.spacedBy(6.dp),verticalAlignment=Alignment.CenterVertically) {
                if (chosen.isEmpty()) {
                    for (name in listOf("All","Active","Paused","Completed","Failed","Torrents"))
                        FilterChip(filter==name,{ filter=name; selected=emptySet() },label={Text(uiText(name))})
                    if (visible.isNotEmpty()) TextButton(onClick={ selected=visible.mapTo(mutableSetOf()) {it.id} }) {Text(uiText("Select all"))}
                    val done=visible.filter { it.state=="complete" && "remove" in it.actions }
                    if (done.isNotEmpty()) TextButton(onClick={dispatch("remove",done)}) {Text(uiText("Clear finished"))}
                } else {
                    TextButton(onClick={ selected=emptySet() }) {Text(uiText("Clear selection")+" ("+chosen.size+")")}
                    if (chosen.size<visible.size) TextButton(onClick={selected=visible.mapTo(mutableSetOf()) {it.id}}) {Text(uiText("Select all"))}
                    for ((command,label) in commandNames) {
                        if (command=="up" || command=="down") continue
                        val count=chosen.count {command in it.actions}
                        if (count>0) TextButton(onClick={dispatch(command,chosen)}) {Text(uiText(label)+" ($count)")}
                    }
                }
            }
            LazyColumn(Modifier.fillMaxWidth().weight(1f)) {
                if (visible.isEmpty()) item {
                    Column(Modifier.padding(Design.Space.md),verticalArrangement=Arrangement.spacedBy(12.dp)) {
                        Text(uiText(if (rows.isEmpty()) "No downloads yet" else "No matching downloads"),style=Design.Font.body,color=chrome.muted)
                        Button(onClick={adding=true}) {Text(uiText("New downloads"))}
                    }
                }
                items(visible,key={it.id}) { row ->
                    Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.Top) {
                        Checkbox(row.id in selected,{ selected=if(it) selected+row.id else selected-row.id })
                        DownloadEntry(row,prefs.getBoolean("showURL"),{scope.launch { context.openRow(model,row) }}) {dispatch(it,listOf(row))}
                    }
                    HorizontalDivider(color=chrome.divider)
                }
            }
        }
    }
}

@Composable
private fun DownloadEntry(row: DownloadRow, showUrl: Boolean, open: () -> Unit, action: (String)->Unit) {
    val context = LocalContext.current
    val chrome = Design.chrome()
    var expanded by remember(row.id) { mutableStateOf(false) }
    Column(Modifier.fillMaxWidth().padding(end=12.dp,bottom=8.dp)) {
        Row(Modifier.fillMaxWidth().clickable { expanded=!expanded }.heightIn(min=48.dp).padding(vertical=8.dp),
            verticalAlignment=Alignment.CenterVertically) {
            Column(Modifier.weight(1f),verticalArrangement=Arrangement.spacedBy(4.dp)) {
                Text(row.name.ifBlank { uiText("Download") },maxLines=if (expanded) 10 else 2,
                    overflow=TextOverflow.Ellipsis,style=Design.Font.body,color=chrome.text)
                Text(row.statusText(context),style=Design.Font.caption,color=chrome.muted)
                if (row.state in activeStates && row.state!="seeding") {
                    if (row.total>0) LinearProgressIndicator(progress={ (row.bytes.toFloat()/row.total).coerceIn(0f,1f) },
                        modifier=Modifier.fillMaxWidth(),color=chrome.accent)
                    else LinearProgressIndicator(Modifier.fillMaxWidth(),color=chrome.accent)
                }
                if (row.error.isNotBlank()) Text(uiText(row.error),style=Design.Font.caption,color=MaterialTheme.colorScheme.error)
            }
            Icon(if (expanded) Icons.Default.ExpandLess else Icons.Default.ExpandMore,
                uiText(if (expanded) "Hide details" else "Show details"),tint=chrome.icon)
        }
        if (expanded) {
            if (showUrl && row.sourceLabel.isNotEmpty()) Note(row.sourceLabel)
            if (row.kind!="system") Note(folderLabel(row.destination))
            if (row.kind=="torrent") TorrentDetails(row)
        }
        Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState())) {
            if (row.state=="complete") TextButton(onClick=open) {
                Text(uiText(if (row.name.endsWith(".torrent",true)) "Review torrent" else if (row.uri.isEmpty()) "Open folder" else "Open"))
            }
            for ((command,label) in commandNames) {
                if (command !in row.actions || (!expanded && command in listOf("up","down","forceStart"))) continue
                TextButton(onClick={action(command)}) {Text(uiText(label))}
            }
        }
    }
}

@Composable
private fun TorrentDetails(row: DownloadRow) {
    val context = LocalContext.current
    Note(uiText("%1 peers · %2 seeds · Ratio %3",row.peers,row.seeds,numberLabel(row.ratio)))
    Note("↑ "+context.downloadSize(row.uploadBytesPerSecond)+"/s · "+uiText("%1 uploaded",context.downloadSize(row.uploadedSize)))
    for (key in listOf("v1","v2")) row.details.optString(key).takeIf { it.isNotBlank() }?.let { Note("$key · $it") }
    val trackers=row.details.optJSONArray("trackers")
    if (trackers!=null) for (i in 0 until minOf(10,trackers.length())) Note(trackers.optString(i))
    val files=row.details.optJSONArray("files") ?: return
    var offset by remember(row.id) { mutableIntStateOf(0) }
    for (i in offset until minOf(offset+12,files.length())) {
        val file=files.optJSONObject(i) ?: continue
        Note(file.optString("path")+" · "+context.downloadSize(file.optLong("size")))
    }
    if (files.length()>12) Row {
        TextButton(onClick={offset-=12},enabled=offset>0) {Text(uiText("Previous"))}
        TextButton(onClick={offset+=12},enabled=offset+12<files.length()) {Text(uiText("Next"))}
    }
}

/** This shortcut deliberately stays small. All commands still use the same queue. */
@Composable
internal fun DownloadsButton(model: BrowserModel) {
    val context = LocalContext.current
    val chrome = Design.chrome()
    val scope = rememberCoroutineScope()
    val privateSession = model.privateDownloads
    var open by remember(privateSession) { mutableStateOf(false) }
    Box {
        IconButton(onClick={open=true}) { Icon(Icons.Default.Download,uiText("Downloads"),tint=chrome.icon) }
        if (open) {
            val queue=remember(privateSession) { DownloadQueue.get(context,privateSession) }
            val rows by queue.rows.collectAsState()
            LaunchedEffect(queue) { queue.refresh() }
            DropdownMenu(expanded=true,onDismissRequest={open=false},containerColor=chrome.toolbar) {
                if (rows.isEmpty()) Text(uiText("No downloads yet"),Modifier.padding(12.dp),color=chrome.muted)
                val recent = rows.asReversed().sortedByDescending {it.state in activeStates}.take(4)
                for (row in recent) {
                    val quick = listOf("pause","resume","retry").firstOrNull {it in row.actions}
                    DropdownMenuItem(text={
                        Column {
                            Text(row.name,maxLines=1,overflow=TextOverflow.Ellipsis,color=chrome.text)
                            Text(row.statusText(context),maxLines=1,overflow=TextOverflow.Ellipsis,style=Design.Font.caption,color=chrome.muted)
                        }
                    },onClick={
                        open=false
                        if (row.state=="complete") scope.launch { context.openRow(model,row) } else model.open(ChromePage.Downloads)
                    },trailingIcon={
                        if (quick!=null) IconButton(onClick={queue.action(row.id,quick)}) {
                            Icon(when(quick) {
                                "pause" -> Icons.Default.Pause
                                "resume" -> Icons.Default.PlayArrow
                                else -> Icons.Default.Refresh
                            },uiText(commandNames.getValue(quick)),tint=chrome.accent)
                        }
                    })
                }
                DropdownMenuItem(text={Text(uiText("Show all downloads"),color=chrome.accent)},
                    onClick={open=false;model.open(ChromePage.Downloads)})
            }
        }
    }
}

@Composable
private fun NewDownloads(model: BrowserModel, queue: DownloadQueue, privateSession: Boolean, dismiss: () -> Unit) {
    val context=LocalContext.current
    val prefs=remember(queue) { DownloadSettings.read(context,privateSession) }
    val select=rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri?.scheme=="content") { dismiss(); model.offerTorrent(uri.toString()) }
    }
    var input by remember(queue) { mutableStateOf("") }
    var error by remember(queue) { mutableStateOf(false) }
    var directory by remember(queue) { mutableStateOf(prefs.getString("saveDirectory")) }
    var paused by remember(queue) { mutableStateOf(prefs.getBoolean("startPaused")) }
    val magnet=input.trim().startsWith("magnet:",true)
    AlertDialog(onDismissRequest=dismiss,title={Text(uiText("New downloads"))},text={
        Column(Modifier.verticalScroll(rememberScrollState())) {
            Field(uiText("HTTPS links or one magnet"),input,true) { input=it;error=it.length>65536 }
            if (error) Text(uiText("Check the links and file name mask."),color=MaterialTheme.colorScheme.error)
            if (!magnet) {
                Note(uiText("Paste one link per line, up to 100. Duplicates are skipped."))
                DownloadFolder(uiText("Save to"),directory,privateSession) { directory=it }
                Toggle(uiText("Start paused"),paused) { paused=it }
            }
            TextButton(onClick={ select.launch(arrayOf("*/*")) }) {
                Text(uiText("Choose a .torrent file"))
            }
        }
    },dismissButton={TextButton(onClick=dismiss) {Text(uiText("Cancel"))}},confirmButton={
        Button(enabled=input.isNotBlank() && input.length<=65536,onClick={
            if (magnet) {
                dismiss()
                model.offerTorrent(input.trim())
            } else {
                val urls=input.lines().map { it.trim() }.filter { it.isNotEmpty() }.distinct()
                if (urls.size !in 1..100 || urls.any {
                    runCatching { val u=java.net.URI(it); !u.scheme.equals("https",true) || u.host.isNullOrBlank() ||
                        u.rawUserInfo!=null || u.port !in -1..65535 || u.port==0 }.getOrDefault(true)
                }) error=true
                else {
                    var added=0
                    runCatching {
                        for (url in urls) {
                            val name=android.webkit.URLUtil.guessFileName(url,null,null)
                            queue.enqueueHttp(url,name,directory,paused)
                            added++
                        }
                    }.onSuccess {
                        if (prefs.getBoolean("rememberDirectory")) DownloadSettings.set(context,privateSession,"saveDirectory",directory)
                        dismiss()
                    }.onFailure {
                        input=urls.drop(added).joinToString("\n")
                        error=true
                    }
                }
            }
        }) {Text(uiText(if (magnet) "Review" else "Add to queue"))}
    })
}
