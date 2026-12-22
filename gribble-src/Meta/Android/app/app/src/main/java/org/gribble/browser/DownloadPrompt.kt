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
fun DownloadPrompt(url: String, name: String, dismiss: () -> Unit) {
    val context = LocalContext.current
    AlertDialog(
        onDismissRequest = dismiss,
        title = { Text(uiText("Save to Downloads?")) },
        text = { Text(uiText("%1\nFrom %2\nAndroid will keep this file and its download record.", name, Uri.parse(url).host)) },
        dismissButton = { TextButton(onClick = dismiss) { Text(uiText("Cancel")) } },
        confirmButton = {
            TextButton(onClick = {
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
