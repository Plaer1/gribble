package org.gribble.browser.ui.shared

import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.*
import org.gribble.browser.model.BrowserModel
import kotlin.math.abs

internal fun Modifier.tabWheel(model: BrowserModel, horizontal: Boolean) = pointerInput(model,horizontal) {
    var remainder = 0f
    var last = 0L
    awaitPointerEventScope {
        while (true) {
            val event = awaitPointerEvent(PointerEventPass.Initial)
            if (event.type != PointerEventType.Scroll) continue
            val change = event.changes.firstOrNull() ?: continue
            val keys = event.keyboardModifiers
            val controls = model.tabControls
            if (keys.isShiftPressed || change.isConsumed || controls.selection.isNotEmpty() ||
                controls.editingAddress!=null || model.tabs.size<2 ||
                !(model.settings.wheelSwitch || keys.isAltPressed || event.buttons.isSecondaryPressed)) {
                remainder=0f
                continue
            }
            val delta = change.scrollDelta
            val amount = if (horizontal && abs(delta.x)>abs(delta.y)) delta.x else delta.y
            if (!amount.isFinite() || amount==0f) continue
            if (change.uptimeMillis-last>500) remainder=0f
            last=change.uptimeMillis
            remainder+=amount
            val steps=remainder.toInt()
            remainder-=steps
            change.consume()
            if (steps!=0) {
                val ids=controls.order()
                val current=ids.indexOf(model.activeTabId)
                if (current>=0) model.selectTab(ids[(current+steps%ids.size).mod(ids.size)])
            }
        }
    }
}
