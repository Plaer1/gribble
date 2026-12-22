package org.gribble.browser.ui.shared

import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusManager
import androidx.compose.ui.input.key.*
import org.gribble.browser.model.BrowserModel

// Keep both halves of Enter in the field. Releasing after focus has moved
// can activate a second toolbar action (new tab on phone, tab cycler on tablet).
internal fun Modifier.addressKeys(model: BrowserModel, focus: FocusManager) = onPreviewKeyEvent {
    if (it.key != Key.Enter && it.key != Key.NumPadEnter) false else {
        if (it.type == KeyEventType.KeyUp) {
            model.submitAddress()
            focus.clearFocus()
        }
        true
    }
}
