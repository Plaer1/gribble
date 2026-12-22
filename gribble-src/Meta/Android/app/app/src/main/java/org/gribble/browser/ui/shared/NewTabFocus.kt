package org.gribble.browser.ui.shared

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.platform.LocalWindowInfo
import org.gribble.browser.model.BrowserModel

@Composable
internal fun Modifier.addressFocus(model: BrowserModel, requester: FocusRequester): Modifier {
    var focused by remember { mutableStateOf(false) }
    val field = focusRequester(requester).onFocusChanged {
        focused = it.isFocused
        model.addressFocus(it.isFocused)
    }
    val manager = LocalFocusManager.current
    if (model.newTabFocus?.page != false) {
        // Switching tabs can end the edit without replacing the toolbar.
        if (focused && !model.isEditingAddress) LaunchedEffect(Unit) {
            if (focused && !model.isEditingAddress) manager.clearFocus()
        }
        return field
    }
    val keyboard = LocalSoftwareKeyboardController.current
    OnNewTab(model, model.activeTabId) {
        // An already focused field won't send another onFocusChanged event.
        requester.requestFocus()
        model.addressFocus(true)
        keyboard?.show()
    }
    return field
}

@Composable
internal fun NewPageFocus(model: BrowserModel, id: Int, focusPage: () -> Unit) {
    if (model.newTabFocus?.page != true) return
    val manager = LocalFocusManager.current
    val keyboard = LocalSoftwareKeyboardController.current
    OnNewTab(model, id) {
        manager.clearFocus()
        keyboard?.hide()
        focusPage()
    }
}

@Composable
private fun OnNewTab(model: BrowserModel, id: Int, move: () -> Unit) {
    val request = model.newTabFocus ?: return
    // The overflow sheet owns the window until dismissal.
    if (id != request.id || !LocalWindowInfo.current.isWindowFocused) return
    LaunchedEffect(request) {
        withFrameNanos { }
        if (model.newTabFocus == request && model.activeTabId == id) {
            model.newTabFocus = null
            if (!model.showMenu && !model.showTabsSheet && !model.isFinding) move()
        }
    }
}
