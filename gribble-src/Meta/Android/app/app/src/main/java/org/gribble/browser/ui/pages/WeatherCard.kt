package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import org.gribble.browser.uiMessagesForWeb

import android.annotation.SuppressLint
import android.content.Context
import android.net.Uri
import android.webkit.*
import androidx.compose.foundation.layout.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.compose.LifecycleResumeEffect
import org.gribble.browser.design.Design
import org.gribble.browser.engine.SceneAssets
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

private const val WEATHER_ORIGIN = "https://weather.invalid"

@SuppressLint("SetJavaScriptEnabled")
internal class WeatherView(context: Context, preferences: String, ink: Int, accent: Int, dark: Boolean,
                           save: (String) -> Unit, credit: () -> Unit, resize: (Int) -> Unit) : WebView(context) {
    private var port: WebMessagePort? = null
    private var active = false
    private var released = false

    init {
        setBackgroundColor(android.graphics.Color.TRANSPARENT)
        settings.apply {
            javaScriptEnabled=true
            allowContentAccess=false
            allowFileAccess=false
            setGeolocationEnabled(false)
            cacheMode=WebSettings.LOAD_NO_CACHE
        }
        fun color(argb: Int) = "#%06x".format(argb and 0xffffff)
        val scheme = if (dark) "dark" else "light"
        val script = SceneAssets.read(context,"weather.js")
        val document = """<!doctype html>
        <meta name="viewport" content="width=device-width,initial-scale=1">
        <meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; form-action 'none'; connect-src https://api.open-meteo.com https://geocoding-api.open-meteo.com">
        <style>
        body{margin:0;font:15px/1.4 sans-serif;color:${color(ink)};color-scheme:$scheme}
        #weather{display:flow-root;padding-bottom:4px}
        h2,[hidden],:empty:not(input){display:none!important}
        p,ol{margin:0 0 10px}ol{list-style:none;padding:0}
        li{padding:5px 0}form{display:flex;gap:6px;margin:10px 0}
        input,button{font:inherit;padding:8px;min-height:44px;border:1px solid #8887;border-radius:12px;background:transparent;color:inherit}
        input{min-width:0;flex:1}button,a{color:${color(accent)}}
        .dashboard-weather-results button{display:block;width:100%;margin:6px 0;text-align:left}
        .dashboard-weather-summary{font:bold 22px sans-serif;margin-top:12px}a{font-size:13px}
        </style><div id="weather"></div>
        <script type="application/json" id="gribble-ui-messages" lang="${context.resources.configuration.locales[0].toLanguageTag()}">${uiMessagesForWeb()}</script>
        <script>$script</script>"""
        webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? {
                if (request.isForMainFrame && request.url.toString() == "$WEATHER_ORIGIN/widget") {
                    return WebResourceResponse("text/html","utf-8",document.byteInputStream())
                }
                val endpoint = request.url.buildUpon().clearQuery().fragment(null).build().toString()
                if (!request.isForMainFrame && request.method == "GET" && endpoint in setOf(
                    "https://geocoding-api.open-meteo.com/v1/search","https://api.open-meteo.com/v1/forecast"
                )) return null
                return WebResourceResponse("text/plain","utf-8",204,"No Content",emptyMap(),null)
            }
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest) = true
            override fun onPageFinished(view: WebView, url: String) {
                if (port != null || released) return
                val pair = createWebMessageChannel()
                port = pair[0]
                pair[0].setWebMessageCallback(object : WebMessagePort.WebMessageCallback() {
                    override fun onMessage(port: WebMessagePort, message: WebMessage) {
                        if (released) return
                        val raw = message.data?.takeIf { it.length <= 4096 } ?: return
                        val json = runCatching { JSONObject(raw) }.getOrNull() ?: return
                        json.optJSONObject("preferences")?.let { save(it.toString()) }
                        if (json.has("height")) resize(json.optInt("height").coerceIn(80,1400))
                        if (json.optBoolean("credit") && active) credit()
                    }
                })
                postWebMessage(WebMessage(preferences,arrayOf(pair[1])),Uri.parse(WEATHER_ORIGIN))
                sendVisibility()
            }
        }
        loadUrl("$WEATHER_ORIGIN/widget")
    }
    private fun sendVisibility() = port?.postMessage(WebMessage(if (active) "visible" else "hidden"))
    fun show(value: Boolean) {
        if (active == value) return
        active=value
        sendVisibility()
    }
    fun release() {
        released=true
        port?.close()
        port=null
        destroy()
    }
}

@Composable
internal fun WeatherCard(model: BrowserModel,visible: Boolean) {
    if (!model.settings.automaticConnections) {
        Note(uiText("Weather is paused. Enable automatic connections in Privacy and security to resume."))
        return
    }
    val c = Design.chrome()
    var height by remember { mutableIntStateOf(145) }
    var foreground by remember { mutableStateOf(false) }
    LifecycleResumeEffect(Unit) {
        foreground=true
        onPauseOrDispose { foreground=false }
    }
    key(c.text,c.accent) {
        AndroidView(factory={ctx ->
            WeatherView(ctx,model.settings.weatherOptions,c.text.toArgb(),c.accent.toArgb(),c.isDark,
                {model.settings.weatherOptions=it},{model.openUrl("https://open-meteo.com/")},{height=it})
        },modifier=Modifier.fillMaxWidth().height(height.dp),onRelease={it.release()},
            update={it.show(foreground && visible)})
    }
}
