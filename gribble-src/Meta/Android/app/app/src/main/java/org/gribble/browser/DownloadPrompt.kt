package org.gribble.browser

import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import org.gribble.browser.downloads.DownloadQueue
import org.gribble.browser.downloads.DownloadSettings
import org.gribble.browser.engine.BlobDownloads

internal data class DownloadOffer(
    val url: String, val name: String, val privateSession: Boolean,
    val cookie: String? = null, val userAgent: String? = null,
)

@Composable
internal fun DownloadPrompt(offer: DownloadOffer, blob: BlobDownloads.Transfer?, dismiss: () -> Unit, open: () -> Unit) {
    val context = LocalContext.current
    val progress = blob?.progress
    val privateSession = offer.privateSession
    val prefs = remember(offer) { DownloadSettings.read(context,privateSession) }
    var directory by remember(offer) { mutableStateOf(prefs.getString("saveDirectory")) }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) runCatching {
            if (!privateSession) context.contentResolver.takePersistableUriPermission(uri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
            directory = uri.toString()
        }.onFailure { Toast.makeText(context,uiText("Could not open folder"),Toast.LENGTH_LONG).show() }
    }
    AlertDialog(
        onDismissRequest = dismiss,
        title = { Text(uiText("Save file?")) },
        text = {
            androidx.compose.foundation.layout.Column {
                Text(offer.name)
                Text(uiText("From %1",blob?.origin ?: Uri.parse(offer.url).host))
                if (privateSession) Text(uiText("The saved file stays on your device after this session."))
                if (blob != null && blob.size >= 0) Text(android.text.format.Formatter.formatFileSize(context,blob.size))
                Text(if (directory.isEmpty()) uiText("Downloads") else Uri.parse(directory).lastPathSegment.orEmpty())
                if (progress != null) {
                    if (blob.size < 0) LinearProgressIndicator()
                    else LinearProgressIndicator(progress = { progress })
                } else if (prefs.getBoolean("askWhereToSave")) {
                    TextButton(onClick = { picker.launch(directory.takeIf(String::isNotEmpty)?.let(Uri::parse)) }) {
                        Text(uiText("Choose folder"))
                    }
                    if (directory.isNotEmpty()) TextButton(onClick = { directory = "" }) { Text(uiText("Use Downloads")) }
                }
            }
        },
        dismissButton = { TextButton(onClick = dismiss) { Text(uiText("Cancel")) } },
        confirmButton = {
            if (progress == null) TextButton(onClick = {
                if (prefs.getBoolean("rememberDirectory")) DownloadSettings.set(context,privateSession,"saveDirectory",directory)
                if (blob != null) return@TextButton blob.start(directory)
                runCatching {
                    DownloadQueue.get(context,privateSession).enqueueHttp(offer.url, offer.name, directory,
                        prefs.getBoolean("startPaused"), offer.cookie, offer.userAgent)
                    dismiss()
                    if (prefs.getBoolean("openManagerOnQueue")) open()
                }.onFailure { Toast.makeText(context, uiText("Could not start download"), Toast.LENGTH_LONG).show() }
            }) { Text(uiText("Download")) }
        }
    )
}
