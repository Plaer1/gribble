package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.webkit.WebView
import androidx.webkit.ScriptHandler
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import org.gribble.browser.data.UserSettings
import org.json.JSONObject

internal const val MEDIA = "Autoplay"
internal const val PLAY = "allow-audio-and-video"
internal const val QUIET = "block-audio"
internal const val STOP = "block-audio-and-video"
internal val mediaPolicies = linkedMapOf(PLAY to uiText("Allow audio and video"),QUIET to uiText("Block audio"),STOP to uiText("Block audio and video"))

internal fun supportsMediaGuard() = WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT)

internal fun siteOrigin(input: String): String? {
    val text=input.trim()
    if (text.isEmpty() || text.startsWith("/") || text.contains('\\')) return null
    val url=if ("://" in text) text else "https://$text"
    val origin=httpsOrigin(url) ?: return null
    val uri=java.net.URI(url)
    if (uri.port==0 || uri.rawAuthority.endsWith(':')) return null
    return origin
}

internal fun UserSettings.saveSite(origin: String, changes: Map<String,String>) {
    require(siteOrigin(origin)==origin)
    val all=decisions()
    val site=all.optJSONObject(origin) ?: JSONObject()
    for ((name,value) in changes) {
        val valid=if(name==MEDIA) mediaPolicies.keys else {
            require(Sensor.entries.any { it.name==name })
            setOf("allow","block")
        }
        if (value=="ask") site.remove(name) else {
            require(value in valid)
            site.put(name,value)
        }
    }
    if (site.length()==0) all.remove(origin) else all.put(origin,site)
    siteDecisions=all.toString()
}

internal fun UserSettings.mediaPolicy(url: String?): String {
    val origin=httpsOrigin(url)
    val rule=origin?.let { decisions().optJSONObject(it)?.optString(MEDIA) }
    return rule?.takeIf { it in mediaPolicies } ?: autoplayPolicy
}

// WebView's gesture setting still permits muted autoplay. Only install the
// extra media-element guard where needed. WebView matches origins natively,
// so no list of other sites is exposed to the document.
internal class MediaPolicy {
    private val installed=mutableListOf<ScriptHandler>()
    private var applied: Pair<String,String>?=null

    fun configure(view: WebView, prefs: UserSettings) {
        val key=prefs.autoplayPolicy to prefs.siteDecisions
        if (key==applied) return
        if (!WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT)) return
        installed.forEach { it.remove() }
        installed.clear()
        applied=key
        val strict=prefs.autoplayPolicy==STOP
        val sites=prefs.decisions()
        val exceptions=sites.keys().asSequence().filter { origin ->
            val policy=sites.optJSONObject(origin)?.optString(MEDIA)
            policy in mediaPolicies && (policy==STOP)!=strict && siteOrigin(origin)==origin
        }.toSet()
        if (strict && exceptions.isNotEmpty()) {
            installed+=WebViewCompat.addDocumentStartJavaScript(view,"window.__gribbleAllowMuted=true",exceptions)
        }
        val origins=if (strict) setOf("*") else exceptions
        if (origins.isNotEmpty()) installed+=WebViewCompat.addDocumentStartJavaScript(view,GUARD,origins)
    }

    companion object {
        private const val GUARD="""(() => {
            if (window.__gribbleAllowMuted) { delete window.__gribbleAllowMuted; return; }
            const active = () => navigator.userActivation.hasBeenActive;
            const original = HTMLMediaElement.prototype.play;
            HTMLMediaElement.prototype.play = function(...args) {
                if (!active()) return Promise.reject(new DOMException('Tap the page to play media','NotAllowedError'));
                return original.apply(this,args);
            };
            document.addEventListener('play', event => {
                if (!active() && event.target instanceof HTMLMediaElement) event.target.pause();
            },true);
        })();"""
    }
}
