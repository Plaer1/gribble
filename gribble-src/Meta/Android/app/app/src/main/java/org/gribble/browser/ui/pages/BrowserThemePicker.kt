package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import org.gribble.browser.design.BrowserColor
import org.json.JSONObject
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.UserSettings
import org.gribble.browser.design.Design

@Composable
internal fun BrowserThemePicker(prefs: UserSettings) {
    val colors = Design.LocalColors.current.themes
    val chrome = Design.chrome()
    Text(uiText("Browser colors"),style = Design.Font.body,color = chrome.text)
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val columns = (maxWidth / (74.dp * LocalDensity.current.fontScale)).toInt().coerceIn(2,6)
        Column(Modifier.selectableGroup(),verticalArrangement = Arrangement.spacedBy(4.dp)) {
            for (row in colors.chunked(columns)) {
                Row(Modifier.fillMaxWidth(),horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    for (theme in row) {
                        val selected = prefs.colorTheme == theme.key
                        val shape = MaterialTheme.shapes.medium
                        Column(Modifier.weight(1f)
                            .then(if (selected) Modifier.background(chrome.accent.copy(alpha=.09f),shape)
                                .border(1.dp,chrome.accent,shape) else Modifier)
                            .selectable(selected,role = Role.RadioButton,onClick = {
                                if (!selected) prefs.applyPreset(theme, chrome.isDark)
                            })
                            .padding(vertical = 7.dp),horizontalAlignment = Alignment.CenterHorizontally) {
                            Box(Modifier.size(30.dp).background(theme.swatch,CircleShape),contentAlignment = Alignment.Center) {
                                if (selected) Icon(Icons.Default.Check,null,Modifier.size(20.dp),
                                    tint = if (theme.swatch.luminance() > .18f) Color.Black else Color.White)
                            }
                            Spacer(Modifier.height(4.dp))
                            Text(theme.label,style = Design.Font.caption,color = if (selected) chrome.accent else chrome.text)
                        }
                    }
                    repeat(columns - row.size) { Spacer(Modifier.weight(1f)) }
                }
            }
        }
    }
    Toggle(uiText("Reduced emojis"),prefs.reducedEmojis,uiText("Use zZ for sleeping tabs. Page text and emoji backgrounds stay the same.")) {
        prefs.reducedEmojis = it
    }
}

private fun UserSettings.applyPreset(theme: BrowserColor, dark: Boolean) {
    val scene = JSONObject(background)
    val controls = JSONObject()
    val preset = theme.preset
    if (theme.key == "open-clank") {
        if (!dark) controls.put("clanker-kene-weave", JSONObject().put("snakeCount", 7))
        scene.put("pattern", if (dark) "clanker-signal-weave" else "clanker-kene-weave")
            .put("color", if (dark) "#62c7e8" else "#2469d8")
            .put("size", 1.8).put("intensity", if (dark) 0.2 else 0.25)
    } else {
        appearance = if (preset.getBoolean("dark")) "dark" else "light"
        scene.put("pattern", preset.getString("pattern")).put("color", preset.getString("effect"))
            .put("size", 1.0).put("intensity", preset.getDouble("intensity"))
    }
    background = scene.put("enabled", scene.getString("pattern") != "none")
        .put("baseColor", preset.optString("page", "")).put("controls", controls).toString()
    selectColorTheme(theme.key)
}
