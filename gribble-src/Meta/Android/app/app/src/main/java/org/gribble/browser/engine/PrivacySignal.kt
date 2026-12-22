package org.gribble.browser.engine

import android.webkit.WebView
import androidx.webkit.CustomHeader
import androidx.webkit.ScriptHandler
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import org.json.JSONArray

internal fun profileHeadersSupported() =
    WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE) &&
        WebViewFeature.isFeatureSupported(WebViewFeature.CUSTOM_REQUEST_HEADERS)

internal class PrivacySignal {
    private var applied: Map<String,String>? = null
    private var script: ScriptHandler? = null

    fun configure(view: WebView, enabled: Boolean, languages: String = "") {
        val headers = buildMap {
            if (enabled) put("Sec-GPC", "1")
            if (languages.isNotEmpty()) put("Accept-Language", languages)
        }
        if (headers == applied) return
        if (profileHeadersSupported()) {
            val profile = WebViewCompat.getProfile(view)
            // Profiles are shared. A newly created tab may inherit the last tab's value.
            for (name in listOf("Sec-GPC","Accept-Language")) {
                profile.clearCustomHeader(name)
                headers[name]?.let { profile.addCustomHeader(CustomHeader(name, it, setOf("*"))) }
            }
        }
        script?.remove()
        script = null
        if (headers.isNotEmpty() && WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT)) {
            val values = JSONArray(languages.split(',').filter { it.isNotEmpty() })
            script = WebViewCompat.addDocumentStartJavaScript(view, """
                (() => {
                    if (location.protocol !== 'https:' && location.protocol !== 'http:') return;
                    const tags = Object.freeze($values);
                    if (tags.length) {
                        Object.defineProperty(navigator, 'language', {get: () => tags[0], enumerable: true});
                        Object.defineProperty(navigator, 'languages', {get: () => tags, enumerable: true});
                    }
                    if ($enabled) Object.defineProperty(navigator, 'globalPrivacyControl', {get: () => true, enumerable: true});
                })();
            """.trimIndent(), setOf("*"))
        }
        applied = headers
    }

    fun navigate(view: WebView, url: String) {
        val headers = applied.orEmpty()
        if (headers.isNotEmpty() && !profileHeadersSupported() && url.startsWith("https://", true))
            view.loadUrl(url, headers)
        else view.loadUrl(url)
    }
}
