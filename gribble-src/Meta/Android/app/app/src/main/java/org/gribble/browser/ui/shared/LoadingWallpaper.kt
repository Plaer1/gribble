package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import android.os.SystemClock
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import kotlinx.coroutines.delay
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

/** Browser chrome only. A document never receives the wallpaper or its settings. */
@Composable
internal fun LoadingWallpaper(model: BrowserModel, id: Int) {
    val started = model.engine.loadingSince(id) ?: return
    if (!model.settings.loadingWallpaper) return
    val json = model.settings.background
    val eligible = remember(json) {
        val scene = JSONObject(json)
        scene.optBoolean("enabled") && scene.optString("pattern") == "clanker-emoji-drift"
    }
    if (!eligible) return
    var visible by remember(id,started) { mutableStateOf(false) }
    LaunchedEffect(id,started) {
        // Skip short requests and never restart the timer on returning to a tab.
        delay(started + 350 - SystemClock.elapsedRealtime())
        val remaining = started + 5000 - SystemClock.elapsedRealtime()
        if (remaining > 0) {
            visible = true
            delay(remaining)
            model.engine.dismissWallpaper(id,started)
        }
    }
    if (visible) {
        Backdrop(model,Modifier.fillMaxSize(),json)
        Box(Modifier.fillMaxSize().semantics { contentDescription = uiText("Loading page") }
            .clickable(onClickLabel = uiText("Show page")) { model.engine.dismissWallpaper(id,started) })
    }
}
