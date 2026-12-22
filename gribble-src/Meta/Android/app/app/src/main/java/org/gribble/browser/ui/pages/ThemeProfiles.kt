package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.ui.Alignment
import org.gribble.browser.data.ThemeMatch
import org.gribble.browser.model.ProfileEdit
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import org.gribble.browser.data.ThemeProfile
import org.gribble.browser.design.Design
import org.json.JSONObject

@Composable
internal fun ThemeProfiles(options: JSONObject, schemes: JSONObject?, match: ThemeMatch?,
                           edit: ProfileEdit?, currentOptions: String, onEdit: (ThemeProfile?) -> Unit, save: (JSONObject) -> Unit) {
    var moveError by remember(options.toString()) { mutableStateOf(false) }
    val presets = options.getJSONArray("presets").objects()
    val profiles = options.getJSONArray("customThemes").objects()
    var query by remember { mutableStateOf("") }
    val terms = query.trim().split(Regex("\\s+")).filter { it.isNotEmpty() }
    val names = presets.associate { it.getString("id") to it.getString("name") }
    fun matches(entry: JSONObject, preset: Boolean): Boolean {
        if (terms.isEmpty()) return true
        val name = if (preset) entry.getString("name") else names[entry.optString("presetId")].orEmpty()
        val patterns = entry.getJSONArray(if (preset) "urls" else "url")
        return terms.all { word -> name.contains(word,true) ||
            (0 until patterns.length()).any { patterns.getString(it).contains(word,true) } }
    }
    Section("Presets and site profiles") {
        Note(uiText("The first matching site profile wins, then the first matching preset. Other sites use your main theme."))
        Row {
            TextButton(onClick={onEdit(ThemeProfile(options,true))}) { Text(uiText("New preset")) }
            TextButton(onClick={onEdit(ThemeProfile(options,false))}) { Text(uiText("New site profile")) }
        }
        val total = profiles.size + presets.size
        if (total > 1 || query.isNotEmpty()) {
            Field(uiText("Filter by site or preset"),query) { query=it }
            if (query.isNotEmpty()) {
                val count = profiles.count { matches(it,false) } + presets.count { matches(it,true) }
                Row(verticalAlignment=Alignment.CenterVertically) {
                    Text(if (count==0) uiText("No matches") else uiText("%1 of %2 · Clear to reorder", count, total),
                        Modifier.weight(1f),style=Design.Font.body,color=Design.chrome().text)
                    TextButton(onClick={query=""}) { Text(uiText("Clear filter")) }
                }
            }
        }
        if (moveError) Note(uiText("Could not change the order. Your previous order is still in use."))
        for (preset in listOf(false,true)) {
            val rows = if (preset) presets else profiles
            rows.forEachIndexed { index, entry ->
                if (!matches(entry,preset)) return@forEachIndexed
                val patterns = entry.getJSONArray(if (preset) "urls" else "url")
                val title = if (preset) entry.getString("name") else patterns.getString(0)
                val theme = entry.getJSONObject("theme")
                val mode = if (theme.getInt("mode")==1) uiText("Dark") else uiText("Light")
                HorizontalDivider()
                Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
                    Text(title,Modifier.weight(1f),style=Design.Font.body)
                    if (rows.size > 1 && terms.isEmpty()) {
                        fun move(delta: Int) {
                            runCatching { ThemeProfile(options,preset,index).move(delta) }
                                .onSuccess(save).onFailure { moveError=true }
                        }
                        IconButton(enabled=index>0,onClick={ move(-1) }) {
                            Icon(Icons.Default.KeyboardArrowUp,uiText("Move %1 up", title))
                        }
                        IconButton(enabled=index<rows.lastIndex,onClick={ move(1) }) {
                            Icon(Icons.Default.KeyboardArrowDown,uiText("Move %1 down", title))
                        }
                    }
                }
                if (terms.isNotEmpty()) {
                    if (!preset) names[entry.optString("presetId")]?.let { Note(uiText("Copied from · %1", it)) }
                    val other = (0 until patterns.length()).asSequence().map { patterns.getString(it) }
                        .firstOrNull { pattern -> pattern != title && terms.any { pattern.contains(it,true) } }
                    if (other != null && patterns.length()>1) Note(other)
                }
                if (match?.preset == preset && match.index == index)
                    Note(uiText("Selected for this site · %1", match.pattern))
                val kind = if (preset) uiText("Preset") else uiText("Site profile")
                val count = when (patterns.length()) {
                    0 -> uiText("Manual")
                    1 -> if (preset) patterns.getString(0) else uiText("1 pattern")
                    else -> uiText("%1 patterns", patterns.length())
                }
                Note(uiText("%1 · %2 · %3% brightness · %4", kind, mode, numberLabel(theme.getDouble("brightness")), count))
                Row {
                    TextButton(onClick={onEdit(ThemeProfile(options,preset,index))}) { Text(uiText("Edit")) }
                    TextButton(onClick={
                        save(JSONObject(options.toString()).put("theme",theme))
                    }) { Text(uiText("Use as main theme")) }
                }
            }
        }
    }
    edit?.let { session ->
        ProfileDialog(session,currentOptions,schemes,presets,options.getJSONObject("theme"),{onEdit(null)}) {
            save(it)
            onEdit(null)
        }
    }
}

@Composable
private fun ProfileDialog(session: ProfileEdit, currentOptions: String, schemes: JSONObject?, presets: List<JSONObject>,
                          main: JSONObject, close: () -> Unit, save: (JSONObject) -> Unit) {
    val draft = session.draft
    val kind = if (draft.preset) "preset" else "site profile"
    var label by session::label
    var sites by session::sites
    var colors by session::colors
    var copied by session::copied
    var error by session::error
    var deleting by session::deleting
    val stale = currentOptions != session.source
    val theme = JSONObject(colors)
    fun set(name: String, value: Any) {
        colors=theme.put(name,value).toString()
        copied=""
    }
    fun commit(build: () -> JSONObject) {
        if (stale) return
        runCatching(build).onSuccess(save).onFailure { error=it.message ?: uiText("Check the theme settings.") }
    }
    Dialog(onDismissRequest={ if (session.changed) session.discarding=true else close() },properties=DialogProperties(usePlatformDefaultWidth=false,dismissOnClickOutside=false,decorFitsSystemWindows=false)) {
        Surface(Modifier.safeDrawingPadding().padding(12.dp).widthIn(max=620.dp).fillMaxWidth().fillMaxHeight(),
            shape=MaterialTheme.shapes.extraLarge,color=Design.chrome().toolbar,contentColor=Design.chrome().text) {
            Column(Modifier.padding(horizontal=18.dp,vertical=12.dp)) {
                Row(Modifier.fillMaxWidth(),verticalAlignment=androidx.compose.ui.Alignment.CenterVertically) {
                    TextButton(onClick=close) { Text(uiText("Cancel")) }
                    Spacer(Modifier.weight(1f))
                    Button(enabled=!stale,onClick={commit { draft.save(label,sites,colors,copied) }}) { Text(uiText("Save")) }
                }
                if (stale) Note(uiText("Saved settings changed. Copy any edits you want to keep, then cancel and reopen this profile."))
                if (error.isNotEmpty()) Text(error,color=MaterialTheme.colorScheme.error)
                Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(vertical=12.dp),
                    verticalArrangement=Arrangement.spacedBy(10.dp)) {
                    Text((if (draft.index<0) uiText("New ") else uiText("Edit "))+kind,style=Design.Font.title)
                    if (draft.preset) Field(uiText("Preset name"),label) { label=it }
                    Field(uiText("Site patterns"),sites,true) { sites=it }
                    Note(if (draft.preset) uiText("One pattern per line. Leave blank to use this preset manually.")
                        else uiText("One pattern per line. These sites will share this theme."))
                    val sources=mapOf("main" to uiText("Main theme")) + presets.associate { "id:"+it.getString("id") to it.getString("name") }
                    Choice(uiText("Copy settings from"),if (copied.isEmpty()) "" else "id:$copied",mapOf("" to uiText("Custom"))+sources) { key ->
                        copied=key.removePrefix("id:").takeIf { key.startsWith("id:") }.orEmpty()
                        if (key=="main") colors=main.toString()
                        if (copied.isNotEmpty()) colors=presets.first { it.getString("id")==copied }.getJSONObject("theme").toString()
                    }
                    Note(uiText("Copying replaces this draft. Later edits to the original won’t change the copy."))
                    HorizontalDivider()
                    ThemeMode(theme,::set)
                    ThemeColors(theme,schemes,::set)
                    ThemeText(theme,set=::set)
                    if (draft.index>=0) TextButton(enabled=!stale,onClick={deleting=true}) { Text(uiText("Remove %1", kind)) }
                    Spacer(Modifier.height(64.dp))
                }
            }
        }
        if (session.discarding) AlertDialog(onDismissRequest={ session.discarding=false },
            title={ Text(uiText("Discard %1 changes?", kind)) },
            text={ Text(uiText("Your edits have not been saved.")) },
            confirmButton={ TextButton(onClick=close) { Text(uiText("Discard")) } },
            dismissButton={ TextButton(onClick={ session.discarding=false }) { Text(uiText("Keep editing")) } })
        if (deleting && !stale) AlertDialog(onDismissRequest={deleting=false},title={Text(uiText("Remove %1?", kind))},
            text={Text(if (draft.preset) uiText("Site profiles keep their copied settings.") else uiText("These sites will fall back to a matching preset or your main theme."))},
            confirmButton={TextButton(onClick={deleting=false; commit { draft.remove() }}) { Text(uiText("Remove")) }},
            dismissButton={TextButton(onClick={deleting=false}) { Text(uiText("Cancel")) }})
    }
}
