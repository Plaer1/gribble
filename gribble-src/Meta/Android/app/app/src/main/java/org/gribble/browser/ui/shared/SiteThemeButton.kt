package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.DarkMode
import androidx.compose.material.icons.filled.LightMode
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.appearanceHost
import org.gribble.browser.design.Design
import org.gribble.browser.engine.SiteTheme
import org.gribble.browser.model.BrowserModel

@Composable
internal fun SiteThemeButton(model: BrowserModel) {
    val page = model.activeTab ?: return
    if (model.isEditingAddress || appearanceHost(page.url) == null) return
    val theme = model.engine.siteTheme(page.id)
    val active = theme == SiteTheme.Light || theme == SiteTheme.Dark
    val chrome = Design.chrome()
    val label = when (theme) {
        SiteTheme.Light -> uiText("Light mode active")
        SiteTheme.Dark -> uiText("Dark mode active")
        SiteTheme.Original -> uiText("Site colors kept")
        null -> uiText("Dark Reader")
    }
    IconButton(onClick = model::showDarkSettings) {
        Icon(if (theme == SiteTheme.Light) Icons.Filled.LightMode else Icons.Filled.DarkMode,
            uiText("%1 · Open site controls", label),
            Modifier.size(32.dp).then(if (active) Modifier.background(chrome.accent.copy(alpha = .16f),CircleShape) else Modifier)
                .padding(6.dp),
            tint = if (active) chrome.accent else chrome.muted)
    }
}
