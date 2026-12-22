package org.gribble.browser.ui.pages

import android.app.DownloadManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.text.format.Formatter
import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.FolderOpen
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.uiText

private data class DownloadRow(val id: Long, val name: String, val status: Int, val bytes: Long, val total: Long) {
    val active get() = status == DownloadManager.STATUS_PENDING || status == DownloadManager.STATUS_RUNNING ||
        status == DownloadManager.STATUS_PAUSED
    val progress get() = if (total > 0) (bytes.toFloat() / total).coerceIn(0f,1f) else null
}

// The provider scopes this query to our app. Keep its records as the only source of truth.
private fun DownloadManager.rows(): List<DownloadRow> {
    return checkNotNull(query(DownloadManager.Query())).use { cursor ->
        val id = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_ID)
        val title = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_TITLE)
        val local = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_LOCAL_URI)
        val status = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_STATUS)
        val bytes = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_BYTES_DOWNLOADED_SO_FAR)
        val total = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_TOTAL_SIZE_BYTES)
        buildList {
            while (cursor.moveToNext()) {
                val file = cursor.getString(local)?.let { Uri.parse(it) }?.takeIf { it.scheme == "file" }
                val name = file?.lastPathSegment ?: cursor.getString(title).orEmpty()
                add(DownloadRow(cursor.getLong(id), name, cursor.getInt(status),
                    cursor.getLong(bytes).coerceAtLeast(0L), cursor.getLong(total)))
            }
        }
    }
}

private fun Context.openSystemDownloads() {
    runCatching { startActivity(Intent(DownloadManager.ACTION_VIEW_DOWNLOADS)) }
        .onFailure { Toast.makeText(this, uiText("Open Downloads in Files"), Toast.LENGTH_SHORT).show() }
}

private suspend fun Context.openDownload(manager: DownloadManager, id: Long) {
    val intent = withContext(Dispatchers.IO) {
        runCatching {
            val uri = checkNotNull(manager.getUriForDownloadedFile(id))
            require(uri.scheme == "content")
            Intent(Intent.ACTION_VIEW).setDataAndType(uri, manager.getMimeTypeForDownloadedFile(id) ?: "*/*")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }.getOrNull()
    }
    if (intent == null || runCatching { startActivity(intent) }.isFailure) openSystemDownloads()
}

@Composable
internal fun DownloadsPage(model: BrowserModel) {
    val chrome = Design.chrome()
    val context = LocalContext.current
    val manager = remember(context) { context.getSystemService(DownloadManager::class.java) }
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    val scope = rememberCoroutineScope()
    var refresh by remember { mutableIntStateOf(0) }
    var rows by remember { mutableStateOf<List<DownloadRow>?>(null) }
    var failed by remember { mutableStateOf(false) }

    LaunchedEffect(lifecycle, manager, refresh) {
        lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
            while (true) {
                val result = withContext(Dispatchers.IO) { runCatching { manager.rows() } }
                failed = result.isFailure
                val current = result.getOrNull() ?: break
                rows = current
                if (current.none { it.active }) break
                delay(1500)
            }
        }
    }

    PageScaffold(uiText("Downloads"), model::closePage, model, actions = {
        IconButton(onClick = { refresh++ }) {
            Icon(Icons.Filled.Refresh, uiText("Refresh"), tint = chrome.icon)
        }
        IconButton(onClick = { context.openSystemDownloads() }) {
            Icon(Icons.Filled.FolderOpen, uiText("Open system Downloads"), tint = chrome.icon)
        }
    }) {
        LazyColumn(Modifier.fillMaxSize().background(chrome.page)) {
            if (failed || rows.isNullOrEmpty()) item {
                if (!failed && rows == null) LinearProgressIndicator(Modifier.fillMaxWidth())
                else Text(if (failed) uiText("Could not load downloads") else uiText("No downloads yet"),
                    Modifier.padding(Design.Space.md), color = chrome.muted, style = Design.Font.body)
            }
            items(rows.orEmpty(), key = { it.id }) { row ->
                DownloadEntry(row) {
                    scope.launch { context.openDownload(manager, row.id) }
                }
                HorizontalDivider(color = chrome.divider)
            }
        }
    }
}

@Composable
private fun DownloadEntry(row: DownloadRow, open: () -> Unit) {
    val chrome = Design.chrome()
    val context = LocalContext.current
    val status = when (row.status) {
        DownloadManager.STATUS_PENDING -> uiText("Waiting")
        DownloadManager.STATUS_RUNNING -> uiText("Downloading")
        DownloadManager.STATUS_PAUSED -> uiText("Paused")
        DownloadManager.STATUS_SUCCESSFUL -> uiText("Completed")
        else -> uiText("Failed")
    }
    val size = Formatter.formatShortFileSize(context, row.bytes)
    val detail = if (row.active && row.total > 0) "$size / ${Formatter.formatShortFileSize(context, row.total)}" else size
    Row(Modifier.fillMaxWidth().padding(horizontal = Design.Space.md, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
            Text(row.name.ifBlank { uiText("Download") }, maxLines = 2, overflow = TextOverflow.Ellipsis,
                style = Design.Font.body, color = chrome.text)
            Text("$status · $detail", style = Design.Font.caption, color = chrome.muted)
            if (row.active) {
                val progress = row.progress
                if (progress != null) LinearProgressIndicator(progress = { progress }, modifier = Modifier.fillMaxWidth(), color = chrome.accent)
                else if (row.status == DownloadManager.STATUS_RUNNING)
                    LinearProgressIndicator(Modifier.fillMaxWidth(), color = chrome.accent)
            }
        }
        if (row.status == DownloadManager.STATUS_SUCCESSFUL) TextButton(onClick = open) {
            Text(uiText("Open"), color = chrome.accent)
        }
    }
}
