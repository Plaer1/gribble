package org.gribble.browser.ui.shared

import androidx.compose.foundation.layout.Box
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextOverflow
import org.gribble.browser.design.Design
import org.gribble.browser.engine.httpsOrigin
import org.gribble.browser.model.BrowserModel

/** Keep the editable URL and selection intact while the idle label starts at the host. */
@Composable
internal fun AddressDisplay(model: BrowserModel, hint: String, style: TextStyle, inner: @Composable () -> Unit) {
    val url = model.addressFieldText
    val compact = !model.isEditingAddress && url.startsWith("https://") && httpsOrigin(url) != null
    val chrome = Design.chrome()
    Box(contentAlignment = Alignment.CenterStart) {
        Box(Modifier.alpha(if (compact) 0f else 1f)) { inner() }
        if (compact || url.isEmpty() && !model.isEditingAddress) {
            Text(if (compact) url.removePrefix("https://") else hint,
                modifier = Modifier.clearAndSetSemantics {},
                style = style, color = if (compact) chrome.text else chrome.muted,
                maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
    }
}
