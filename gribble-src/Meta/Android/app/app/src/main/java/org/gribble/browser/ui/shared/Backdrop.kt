package org.gribble.browser.ui.shared

import android.annotation.SuppressLint
import android.content.Context
import android.view.MotionEvent
import android.webkit.WebView
import android.webkit.WebViewClient
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import org.gribble.renderercheck.KitchenPack
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.viewinterop.AndroidView
import org.gribble.browser.design.Design
import org.gribble.browser.engine.SceneAssets
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

/** Noninteractive, offline surface for Gribble's desktop dashboard renderer. */
@SuppressLint("SetJavaScriptEnabled")
internal class SceneView(context: Context) : WebView(context) {
    private val pack = KitchenPack.get(context)
    private val spriteUrl = Regex("""https://scene\.invalid/pack/([0-9]{1,10})\.webp""")
    private var ready = false
    private var config = ""
    private var dark = false
    private var sprites = false
    init {
        isFocusable = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        setBackgroundColor(android.graphics.Color.TRANSPARENT)
        settings.apply {
            javaScriptEnabled = true
            allowContentAccess = false
            allowFileAccess = false
            blockNetworkLoads = true
        }
        webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? {
                val source = pack ?: return null
                val seed = spriteUrl.matchEntire(request.url.toString())?.groupValues?.get(1)?.toLong()
                    ?.takeIf { it <= 0xffffffffL } ?: return null
                return WebResourceResponse("image/webp", null, source.image(seed).inputStream())
            }

            override fun onPageFinished(view: WebView, url: String) {
                ready = true
                resizeScene()
                drawScene()
            }
        }
        loadDataWithBaseURL("https://scene.invalid/", """<!doctype html><meta name="viewport" content="width=device-width, initial-scale=1">
            <style>html,body,#scene{margin:0;position:relative;width:100%;height:100%;overflow:hidden}</style>
            <div id="scene"></div><script>${SceneAssets.read(context,"scene.js")}</script>""", "text/html", "utf-8", null)
    }
    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w,h,oldw,oldh)
        if (ready) resizeScene()
    }
    private fun resizeScene() {
        val pixels = height / resources.displayMetrics.density
        evaluateJavascript("document.documentElement.style.height = document.body.style.height = document.getElementById('scene').style.height = '${pixels}px'; window.dispatchEvent(new Event('resize'))",null)
    }
    override fun dispatchTouchEvent(event: MotionEvent) = false
    fun show(json: String, night: Boolean) {
        if (config == json && dark == night) return
        config = json
        dark = night
        drawScene()
    }
    private fun drawScene() {
        if (!ready || config.isEmpty()) return
        val images = if (sprites) "null" else SceneAssets.sprites(context, JSONObject(config))
        if (images != "null") sprites = true
        val mode = if (dark) "dark" else "light"
        evaluateJavascript("""
            (() => {
                const config = $config;
                const host = document.getElementById("scene");
                const fresh = $images;
                if (fresh) window.artwork = fresh;
                if (!fresh && window.effect && host.dataset.theme === '$mode' && config.lowMotion === window.still) {
                    window.effect.updatePreferences(config);
                } else {
                    window.effect?.dispose();
                    window.still = config.lowMotion;
                    host.dataset.theme = document.documentElement.dataset.theme = '$mode';
                    window.effect = gribbleScene(host,config,window.artwork,true,${pack?.size() ?: 0});
                }
            })();
        """.trimIndent(), null)
    }
}

internal fun sceneBase(scene: JSONObject, fallback: Color): Color =
    runCatching { Color(android.graphics.Color.parseColor(scene.optString("baseColor"))) }.getOrDefault(fallback)

@Composable
fun Backdrop(model: BrowserModel, modifier: Modifier = Modifier, json: String = model.settings.background, dark: Boolean? = null) {
    val scene = remember(json) { JSONObject(json) }
    val chrome = Design.chrome()
    val color = remember(json, chrome.page) {
        sceneBase(scene, chrome.page)
    }
    Box(modifier.background(color)) {
        if (scene.optBoolean("enabled") && scene.optString("pattern") != "none") {
            AndroidView(factory = { SceneView(it) }, modifier = Modifier.fillMaxSize(),
                update = { it.show(json, dark ?: chrome.isDark) }, onRelease = { it.destroy() })
        }
    }
}
