package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel

@Composable
internal fun DarkFiles(model: BrowserModel, action: String?, consume: () -> Unit) {
    val prefs = model.settings
    val resolver = LocalContext.current.contentResolver
    val scope = rememberCoroutineScope()
    var pending by remember { mutableStateOf<DarkImport?>(null) }
    var reset by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf(false) }
    var status by remember { mutableStateOf("") }
    fun <T> perform(label: String, work: () -> T, done: (T) -> Unit) {
        busy = true
        status = label
        scope.launch {
            try {
                done(withContext(Dispatchers.IO) { work() })
            } catch (cancel: CancellationException) {
                throw cancel
            } catch (failure: Exception) {
                status = failure.message ?: uiText("Could not read or write this file.")
            } finally {
                busy = false
            }
        }
    }
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) {
            val options = prefs.darkOptions
            val enabled = prefs.darkEnabled
            val overrides = prefs.darkOverrides
            perform(uiText("Saving settings…"), {
                val text = exportDarkOptions(options,enabled,overrides)
                requireNotNull(resolver.openOutputStream(uri,"wt")).bufferedWriter().use { it.write(text) }
            }) { status = uiText("Settings exported.") }
        }
    }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) perform(uiText("Checking settings…"), {
            requireNotNull(resolver.openInputStream(uri)).use { DarkImport(it) }
        }) {
            pending = it
            status = ""
        }
    }
    LaunchedEffect(action) {
        when (action) {
            "dark-import" -> {
                consume()
                pick.launch(arrayOf("application/json","text/plain"))
            }
            "dark-export" -> {
                consume()
                export.launch("gribble-appearance.json")
            }
        }
    }
    Section("Backup and reset") {
        Note(uiText("Backups can include site lists, custom CSS and schedule coordinates. Only import files you trust."))
        Row {
            TextButton(enabled=!busy,onClick={ export.launch("gribble-appearance.json") }) { Text(uiText("Export")) }
            TextButton(enabled=!busy,onClick={ pick.launch(arrayOf("application/json","text/plain")) }) { Text(uiText("Import")) }
            TextButton(enabled=!busy,onClick={ reset=true }) { Text(uiText("Reset")) }
        }
        if (status.isNotEmpty()) Note(status)
    }
    val review = pending
    if (review != null || reset) {
        fun dismiss() { pending = null; reset = false }
        AlertDialog(onDismissRequest=::dismiss,
            title={ Text(if (review == null) uiText("Reset appearance options?") else uiText("Import website appearance?")) },
            text={
                Column(Modifier.verticalScroll(rememberScrollState()),verticalArrangement=Arrangement.spacedBy(10.dp)) {
                    if (model.darkDrafts.unsaved.isNotEmpty()) Text(uiText("This will discard your unapplied Dark Reader edits."))
                    if (review == null) {
                        Text(uiText("Restore the default theme, schedule, site lists and local fixes. This removes presets, site profiles and custom CSS."))
                        Text(uiText("Keeps your Recolor websites switch and manual site choices."))
                    } else {
                        Text(review.summary)
                        Text(uiText("Replaces your appearance options, including custom CSS, lists, manual choices and automation."))
                        if (review.notes.isNotEmpty()) Text(uiText("Import notes"),style=MaterialTheme.typography.titleSmall)
                        review.notes.forEach { Text(it) }
                    }
                }
            },
            confirmButton={ TextButton(onClick={
                if (review == null) prefs.resetDarkOptions() else review.applyTo(prefs)
                model.darkDrafts.clear()
                status = if (review == null) uiText("Appearance options reset.") else uiText("Settings imported.")
                dismiss()
                model.engine.refreshAppearance()
            }) { Text(if (review == null) uiText("Reset") else uiText("Import")) } },
            dismissButton={ TextButton(onClick=::dismiss) { Text(uiText("Cancel")) } })
    }
}
