package org.gribble.browser

import android.app.DownloadManager
import android.net.Uri
import android.os.Environment
import android.widget.Toast
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.platform.LocalContext

@Composable
internal fun DownloadPrompt(url: String, name: String, blob: org.gribble.browser.engine.BlobDownloads.Transfer?, dismiss: () -> Unit) {
    val context = LocalContext.current
    val progress = blob?.progress
    AlertDialog(
        onDismissRequest = dismiss,
        title = { Text(uiText("Save to Downloads?")) },
        text = {
            androidx.compose.foundation.layout.Column {
                Text(uiText("%1\nFrom %2\nAndroid will keep this file and its download record.", name, blob?.origin ?: Uri.parse(url).host))
                if (blob != null && blob.size >= 0) Text(android.text.format.Formatter.formatFileSize(context,blob.size))
                if (progress != null) {
                    if (blob.size < 0) androidx.compose.material3.LinearProgressIndicator()
                    else androidx.compose.material3.LinearProgressIndicator(progress = { progress })
                }
            }
        },
        dismissButton = { TextButton(onClick = dismiss) { Text(uiText("Cancel")) } },
        confirmButton = {
            if (progress == null) TextButton(onClick = {
                if (blob != null) return@TextButton blob.start()
                dismiss()
                runCatching {
                    val request = DownloadManager.Request(Uri.parse(url))
                        .setTitle(name)
                        .setDestinationInExternalPublicDir(Environment.DIRECTORY_DOWNLOADS, name)
                        .setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED)
                    context.getSystemService(DownloadManager::class.java).enqueue(request)
                }.onFailure { Toast.makeText(context, uiText("Could not start download"), Toast.LENGTH_LONG).show() }
            }) { Text(uiText("Download")) }
        }
    )
}
