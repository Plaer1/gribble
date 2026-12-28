package org.gribble.browser.engine

import android.content.Context
import android.widget.Toast
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.uiText
import org.json.JSONObject

internal fun BrowserModel.openVideoTools(context: Context) {
    fun message(text: String) = Toast.makeText(context, uiText(text), Toast.LENGTH_SHORT).show()
    val id = activeTabId
    val view = engine.webViewForTab(id)
    if (view == null || !view.isAttachedToWindow || !view.settings.javaScriptEnabled ||
        view.url?.startsWith("https://") != true) {
        message("Open an HTTPS WebView tab with JavaScript enabled.")
        return
    }
    val options = JSONObject()
        .put("sharp", settings.videoSharpen)
        .put("blend", settings.videoBlend)
        .put("hz", view.display?.refreshRate ?: 60f)
        .put("limit", settings.displayRate.toIntOrNull() ?: 0)
        .put("seek", uiText("Seek"))
        .put("exit", uiText("Exit"))
        .put("play", uiText("Play"))
        .put("pause", uiText("Pause"))
    val program = context.assets.open("video-tools.js").bufferedReader().use { it.readText() }
    view.evaluateJavascript("($program)($options)") { result ->
        if (activeTabId != id || engine.webViewForTab(id) !== view) return@evaluateJavascript
        when (result) {
            "\"ok\"" -> Unit
            "\"missing\"" -> message("Start a video on this page first.")
            else -> message("This video or GPU does not support enhanced playback.")
        }
    }
}
