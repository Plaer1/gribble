package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Row
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.InputStream

internal enum class RuleFile(val key: String, val section: String, val filename: String) {
    Hosts("hosts","Site exceptions","gribble-trusted-hostnames.txt"),
    Filters("filters","My filters","gribble-custom-filters.txt"),
    Dynamic("rules","Dynamic rules","gribble-dynamic-rules.txt");

    fun accepts(action: String?) = action=="$key-export" || (this!=Hosts && action=="$key-import")

    fun read(input: InputStream): String {
        require(this!=Hosts)
        val limit = if (this==Filters) 65536*3 else 1024*1024
        val bytes = input.readNBytes(limit+1)
        require(bytes.size <= limit) { if (this==Filters) uiText("Use Filter lists for larger files.") else uiText("Dynamic rules must fit in 1 MiB.") }
        val text = bytes.decodeToString(throwOnInvalidSequence=true).removePrefix("\uFEFF")
            .replace("\r\n","\n").replace('\r','\n')
        require('\u0000' !in text) { uiText("Choose a UTF-8 text file.") }
        require(this!=Filters || text.length<=65536) { uiText("Use Filter lists for more than 65,536 characters.") }
        return text
    }

    fun export(saved: String) = if (this!=Hosts) saved else
        saved.lineSequence().filter { it.isNotBlank() }.distinct().sorted().joinToString("\n",postfix="\n")
}

@Composable
internal fun RuleEditor(file: RuleFile, label: String, saved: String, action: String?, consume: () -> Unit,
                        save: (String) -> Unit) {
    val resolver = LocalContext.current.contentResolver
    val scope = rememberCoroutineScope()
    var draft by remember(saved) { mutableStateOf(saved) }
    var status by remember(saved) { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    var replacement by remember { mutableStateOf<String?>(null) }
    fun stage(text: String) {
        draft = text
        status = if (draft==saved) uiText("The file matches your saved rules.") else uiText("Review the imported text, then tap Apply to replace your saved rules.")
    }
    val load = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri!=null) scope.launch {
            busy = true
            try {
                val text = withContext(Dispatchers.IO) {
                    requireNotNull(resolver.openInputStream(uri)) { uiText("Could not open this file.") }.use(file::read)
                }
                if (draft!=saved && draft!=text) replacement=text else stage(text)
            } catch (cancelled: CancellationException) { throw cancelled }
            catch (error: IllegalArgumentException) { status = error.message ?: uiText("Invalid rules file.") }
            catch (_: Exception) { status = uiText("Could not read this file. Choose UTF-8 text.") }
            finally { busy=false }
        }
    }
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("text/plain")) { uri ->
        if (uri!=null) scope.launch {
            busy=true
            status = try {
                withContext(Dispatchers.IO) {
                    requireNotNull(resolver.openOutputStream(uri,"wt")).bufferedWriter().use { it.write(file.export(saved)) }
                }
                uiText("Saved text exported.")
            } catch (cancelled: CancellationException) { throw cancelled }
            catch (_: Exception) { uiText("Could not export this file.") }
            finally { busy=false }
        }
    }
    fun pick(importing: Boolean) {
        try {
            if (importing) load.launch(arrayOf("text/*","application/octet-stream"))
            else export.launch(file.filename)
        } catch (_: android.content.ActivityNotFoundException) { status=uiText("No document picker is available.") }
    }
    LaunchedEffect(action) {
        if (file.accepts(action)) {
            consume()
            pick(action=="${file.key}-import")
        }
    }
    replacement?.let { text ->
        AlertDialog(onDismissRequest={ replacement=null }, title={ Text(uiText("Replace your unsaved edits?")) },
            text={ Text(uiText("The file will open in the editor. Saved rules stay unchanged until you tap Apply.")) },
            dismissButton={ TextButton(onClick={ replacement=null }) { Text(uiText("Keep edits")) } },
            confirmButton={ TextButton(onClick={ replacement=null; stage(text) }) { Text(uiText("Replace edits")) } })
    }
    Row {
        if (file!=RuleFile.Hosts) TextButton(enabled=!busy,onClick={ pick(true) }) { Text(uiText("Import text")) }
        TextButton(enabled=!busy && saved.isNotEmpty(),onClick={ pick(false) }) { Text(uiText("Export saved")) }
    }
    Field(label,draft,true) { draft=it; status="" }
    if (status.isNotBlank()) Note(status)
    if (draft!=saved) Row {
        TextButton(enabled=!busy,onClick={ draft=saved; status="" }) { Text(uiText("Cancel")) }
        Button(enabled=!busy,onClick={
            try { save(draft); status="" }
            catch (error: IllegalArgumentException) { status=error.message ?: uiText("Check your rules.") }
        }) { Text(uiText("Apply")) }
    }
}
