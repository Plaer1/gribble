package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import org.gribble.browser.model.BrowserModel

internal data class DataRemoval(val range: HistoryRange, val history: Boolean,
    val downloads: Boolean, val storage: Boolean, val cache: Boolean) {
    init {
        require(history || downloads || storage || cache)
    }

    companion object {
        const val EXTRA = "gribble.reviewRemoval"

        // This describes a review only. The editor cannot authorize deletion.
        fun fromEditor(value: String?): DataRemoval? {
            val match = Regex("review-data/(lastHour|last4Hours|today|all)/([01]{4})")
                .matchEntire(value ?: return null) ?: return null
            val range = when (match.groupValues[1]) {
                "lastHour" -> HistoryRange.Hour
                "last4Hours" -> HistoryRange.FourHours
                "today" -> HistoryRange.Today
                else -> HistoryRange.All
            }
            val bits = match.groupValues[2]
            return runCatching {
                DataRemoval(range,bits[0]=='1',bits[1]=='1',bits[2]=='1',bits[3]=='1')
            }.getOrNull()
        }
    }
}

@Composable
internal fun RemovalReview(model: BrowserModel, selection: DataRemoval, dismiss: () -> Unit) {
    val context = androidx.compose.ui.platform.LocalContext.current.applicationContext
    with(selection) {
        val timed = range != HistoryRange.All && (storage || cache)
        val running = model.engine.nativeTabs.values.any { it.surface != null }
        val canClear = !timed || running || history || downloads
        AlertDialog(onDismissRequest=dismiss, title={Text(uiText("Clear selected data?"))},
            text={Text(listOfNotNull(range.label,
                uiText("History, recently closed tabs and blocking log").takeIf { history },
                uiText("Clears all saved Gribble Back and Forward addresses. Open tabs keep working but won’t save their history again.").takeIf {
                    history && model.settings.restoreGribbleHistory && model.settings.restoreGribble
                },
                uiText("Download history (files stay on your device)").takeIf { downloads },
                uiText("Cookies and site storage (may sign you out)").takeIf { storage },
                uiText("Cached files").takeIf { cache },
                uiText("Only open Gribble tabs are included for site data and cache. WebView data stays on your device.").takeIf { timed && running },
                uiText("No open Gribble sessions. Site data and cache will stay on your device.").takeIf { timed && !running },
                uiText("Gribble also clears the entire temporary memory cache.").takeIf { timed && cache && running },
                uiText("Includes WebView and open Gribble tabs.").takeIf { !timed && (storage || cache) },
                uiText("Open sites can save new data.").takeIf { (storage || cache) && (!timed || running) }).joinToString("\n"))},
            dismissButton={TextButton(onClick=dismiss) {Text(uiText("Cancel"))}},
            confirmButton={TextButton(enabled=canClear,onClick={
                val since = range.start()
                if (history) model.clearHistory(since)
                if (downloads) {
                    model.library.clearDownloads(since)
                    org.gribble.browser.downloads.DownloadQueue.get(context).clearHistory(since)
                }
                if ((storage || cache) && (!timed || running)) model.engine.clearBrowsingData(storage,cache,since) { failed ->
                    if (failed > 0) android.widget.Toast.makeText(context,
                        uiText("Some Gribble tabs didn’t confirm clearing. Try again or close those tabs."),
                        android.widget.Toast.LENGTH_LONG).show()
                }
                dismiss()
            }) { Text(uiText("Clear data")) }})
    }
}
