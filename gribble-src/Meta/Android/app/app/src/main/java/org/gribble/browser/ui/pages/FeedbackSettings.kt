package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import android.content.ClipData
import android.content.ClipboardManager
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.gribble.browser.BuildConfig
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import java.text.DateFormat
import java.util.Date

@Composable
internal fun FeedbackSettings(model: BrowserModel) {
    val prefs = model.settings
    val context = LocalContext.current
    val info = uiText("Gribble Android %1 · API %2\n%3\n%4", BuildConfig.VERSION_NAME, android.os.Build.VERSION.SDK_INT, model.engine.version, android.os.Build.MODEL)
    fun copy(text: String) {
        context.getSystemService(ClipboardManager::class.java)
            .setPrimaryClip(ClipData.newPlainText(uiText("Gribble diagnostics"),text))
    }
    Section("Feedback and diagnostics") {
        Toggle(uiText("Feedback in address bar"),prefs.showFeedback,uiText("Open this panel from the toolbar.")) { prefs.showFeedback=it }
        Note(info)
        TextButton(onClick={ copy(info) }) { Text(uiText("Copy diagnostics")) }
        TextButton(onClick={model.closePage();model.newTab("https://github.com/Plaer1/gribble/issues")}) { Text(uiText("Open Gribble issues")) }
    }
    Section("Crash review") {
        val since = prefs.reviewSince
        Toggle(uiText("Review crashes on this device"),since > 0,
            uiText("Show up to 10 recent crashes and freezes recorded by Android since enabling. Nothing is uploaded.")) {
            prefs.setCrashReview(it)
        }
        Note(uiText("Gribble saves only the start time for review. Android manages its own records."))
        if (since > 0) key(since) {
            var entries by remember { mutableStateOf<List<ExitSummary>?>(null) }
            var failed by remember { mutableStateOf(false) }
            LaunchedEffect(since) {
                entries = withContext(Dispatchers.IO) {
                    try { recentExits(context,since) }
                    catch (_: RuntimeException) { null }
                }
                failed = entries == null
            }
            when {
                failed -> Note(uiText("Android could not provide crash summaries."))
                entries == null -> Note(uiText("Checking local reports…"))
                entries.isNullOrEmpty() -> Note(uiText("No crashes recorded since review began."))
                else -> {
                    entries.orEmpty().forEach { entry ->
                        val summary = entry.kind + " · " + DateFormat.getDateTimeInstance().format(Date(entry.time))
                        HorizontalDivider()
                        Note(summary)
                        TextButton(onClick={ copy("$info\n$summary") }) { Text(uiText("Copy with diagnostics")) }
                    }
                    TextButton(onClick={ prefs.crashReviewStart = System.currentTimeMillis().toString() }) {
                        Text(uiText("Dismiss all summaries"))
                    }
                }
            }
        }
    }
}
