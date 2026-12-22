package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Fullscreen
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

@Composable
internal fun AppearanceShortcuts(model: BrowserModel, patterns: List<JSONObject>,
                                 open: (Panel) -> Unit, preview: () -> Unit) {
    val chrome = Design.chrome()
    val settings = model.settings
    val options = remember(settings.darkOptions) { JSONObject(settings.darkOptions) }
    val theme = options.getJSONObject("theme")
    val mode = if (theme.getInt("mode") == 1) "dark" else "light"
    val engine = themeEngines[theme.getString("engine")].orEmpty()
    val scene = remember(settings.background) { JSONObject(settings.background) }
    val effect = patterns.firstOrNull { it.getString("key") == scene.optString("pattern") }
    val background = when {
        effect == null || effect.getString("key") == "none" -> uiText("Choose a pattern")
        !scene.optBoolean("enabled") -> uiText("%1 · Off", uiText(effect.getString("title")))
        scene.optBoolean("lowMotion") -> uiText("%1 · Low motion", uiText(effect.getString("title")))
        else -> uiText(effect.getString("title"))
    }
    fun swatch(field: String) = Color(android.graphics.Color.parseColor(theme.getString(mode+"Scheme"+field+"Color")))
    Column(Modifier.fillMaxWidth().background(chrome.toolbar,RoundedCornerShape(Design.corner(14.dp)))) {
        Shortcut(Panel.Dark,buildList {
            add(engine)
            add(if (mode == "dark") uiText("Dark") else uiText("Light"))
            val schedule = options.getJSONObject("automation")
            if (schedule.getString("mode") != "none") add(when {
                !schedule.getBoolean("enabled") -> uiText("Paused")
                schedule.getString("mode") == "location" && model.scheduleActive == null -> uiText("Needs location")
                else -> uiText("Scheduled")
            })
        }.joinToString(" · "),open, {
            Box(Modifier.size(40.dp).background(swatch("Background"),RoundedCornerShape(10.dp)),contentAlignment=Alignment.Center) {
                Text(uiText("Aa"),color=swatch("Text"),style=Design.Font.comic(19,FontWeight.Bold))
            }
        }) {
            Switch(settings.darkEnabled,model::updateForceDark,Modifier.semantics { contentDescription = uiText("Recolor websites") })
        }
        HorizontalDivider(Modifier.padding(start=66.dp,end=14.dp),color=chrome.separator)
        Shortcut(Panel.Background,background,open,{
            Icon(Panel.Background.icon,null,Modifier.size(27.dp),tint=chrome.accent)
        }) {
            IconButton(onClick=preview) { Icon(Icons.Default.Fullscreen,uiText("Preview backgrounds"),tint=chrome.accent) }
        }
    }
}

@Composable
private fun Shortcut(panel: Panel, detail: String, open: (Panel) -> Unit,
                     leading: @Composable () -> Unit, action: @Composable () -> Unit) {
    val chrome = Design.chrome()
    Row(Modifier.fillMaxWidth().padding(end=14.dp),verticalAlignment=Alignment.CenterVertically) {
        Row(Modifier.weight(1f).clip(RoundedCornerShape(Design.corner(14.dp)))
            .clickable { open(panel) }.padding(horizontal=14.dp,vertical=10.dp),
            verticalAlignment=Alignment.CenterVertically) {
            Box(Modifier.size(40.dp),contentAlignment=Alignment.Center) { leading() }
            Column(Modifier.weight(1f).padding(start=12.dp)) {
                Text(uiText(panel.title),style=Design.Font.comic(16,FontWeight.Bold),color=chrome.text)
                Text(detail,style=Design.Font.caption,color=chrome.muted)
            }
        }
        action()
    }
}
