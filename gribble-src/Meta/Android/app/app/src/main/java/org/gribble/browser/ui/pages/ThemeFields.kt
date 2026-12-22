package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.DarkDrafts
import org.json.JSONObject

internal val themeEngines = linkedMapOf("dynamicTheme" to uiText("Dynamic"),"staticTheme" to uiText("Static"),"cssFilter" to uiText("CSS filter"),"svgFilter" to uiText("SVG filter"))

@Composable
internal fun ThemeMode(theme: JSONObject, set: (String,Any) -> Unit) {
    Choice(uiText("Engine"),theme.getString("engine"),themeEngines) { set("engine",it) }
    Choice(uiText("Mode"),theme.getString("mode"),mapOf("1" to uiText("Dark"),"0" to uiText("Light"))) { set("mode",it.toInt()) }
    Toggle(uiText("Use patterns other than Emoji Drift on websites"),theme.getBoolean("useBrowserBackground"),
        uiText("Show the selected pattern in Light and Dark modes. Emoji Drift follows Show pattern even when this is off.")) { set("useBrowserBackground",it) }
}

@Composable
internal fun ThemeColors(theme: JSONObject, schemes: JSONObject?, set: (String,Any) -> Unit) {
    Note(uiText("Tap a value to edit or reset it."))
    for ((name,max) in listOf("brightness" to 200.0,"contrast" to 200.0,"grayscale" to 100.0,"sepia" to 100.0)) {
        Range(uiText(name.replaceFirstChar(Char::uppercase)),theme.getDouble(name),0.0,max,unit="%",default=if (max==200.0) 100.0 else 0.0) { set(name,it) }
    }
    if (theme.getString("engine") == "dynamicTheme") {
        PaletteEditor(theme, schemes, set)
        Ink(uiText("Selection"),theme.getString("selectionColor"),InkMode.Website) { set("selectionColor",it) }
        Ink(uiText("Scrollbar"),theme.getString("scrollbarColor"),InkMode.Website) { set("scrollbarColor",it) }
        Toggle(uiText("Style form controls"),theme.getBoolean("styleSystemControls")) { set("styleSystemControls",it) }
    }
}

@Composable
private fun PaletteEditor(theme: JSONObject, schemes: JSONObject?, set: (String,Any) -> Unit) {
    val active = if (theme.getInt("mode") == 1) "dark" else "light"
    var mode by rememberSaveable(active) { mutableStateOf(active) }
    val chrome = Design.chrome()
    Note(uiText("Choose a palette to edit. Page mode stays the same."))
    Row(Modifier.fillMaxWidth().selectableGroup(),horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        for (scheme in listOf("dark","light")) {
            val selected = mode == scheme
            val shape = MaterialTheme.shapes.medium
            fun ink(field: String) = Color(android.graphics.Color.parseColor(theme.getString(scheme+"Scheme"+field+"Color")))
            Column(Modifier.weight(1f).border(if (selected) 2.dp else 1.dp,
                if (selected) chrome.accent else chrome.separator,shape)
                .selectable(selected, role = Role.Tab, onClick = { mode = scheme }).padding(8.dp),
                horizontalAlignment = Alignment.CenterHorizontally) {
                Box(Modifier.fillMaxWidth().background(ink("Background"),MaterialTheme.shapes.small)
                    .padding(vertical = 8.dp),contentAlignment = Alignment.Center) {
                    Text(uiText("Aa"),style = MaterialTheme.typography.headlineSmall,color = ink(uiText("Text")))
                }
                Text(if (scheme == "dark") uiText("Dark palette") else uiText("Light palette"),
                    modifier = Modifier.padding(top = 6.dp),color = if (selected) chrome.accent else chrome.text)
            }
        }
    }
    key(mode) {
        val colors = schemes?.optJSONObject(mode)
        if (colors != null) {
            val names = colors.keys().asSequence().toList().sorted()
            Choice(uiText("Palette"),theme.getString(mode+"ColorScheme"),names.associateWith { it }) {
                val palette = colors.getJSONObject(it)
                theme.put(mode+"SchemeBackgroundColor",palette.getString("backgroundColor"))
                theme.put(mode+"SchemeTextColor",palette.getString("textColor"))
                set(mode+"ColorScheme",it)
            }
        }
        for ((key,label) in listOf("Background" to uiText("Page background"),"Text" to uiText("Page text"))) {
            val name = mode+"Scheme"+key+"Color"
            val other = if (key=="Text") "Background" else "Text"
            Ink(label,theme.getString(name),InkMode.Palette,theme.getString(mode+"Scheme"+other+"Color"),key=="Text") {
                theme.put(mode+"ColorScheme","Default")
                set(name,it)
            }
        }
    }
}

@Composable
internal fun ThemeText(theme: JSONObject, drafts: DarkDrafts? = null,
                       applyText: ((String,String) -> Unit)? = null, set: (String,Any) -> Unit) {
    @Composable fun text(key: String, label: String, multi: Boolean = false) {
        val value = theme.getString(key)
        if (drafts==null) Field(label,value,multi) { set(key,it) }
        else DarkTextField(drafts,key,label,value,multi) { requireNotNull(applyText)(key,it) }
    }
    Toggle(uiText("Use custom page font"),theme.getBoolean("useFont")) { set("useFont",it) }
    if (theme.getBoolean("useFont") || drafts?.get("fontFamily")!=null) text("fontFamily",uiText("Font family"))
    Range(uiText("Text stroke"),theme.getDouble("textStroke"),0.0,2.0,0.1,uiText(" px"),default=0.0) { set("textStroke",it) }
    text("stylesheet",uiText("Custom stylesheet"),true)
}
