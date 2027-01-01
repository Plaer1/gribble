package org.gribble.browser.engine

import android.webkit.CookieManager
import android.webkit.WebStorage
import android.webkit.WebView
import androidx.webkit.ProfileStore
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import java.util.UUID

/** A fresh, non-reused profile for each group of concurrent no-history tabs. */
internal class SessionStorage {
    private var name: String? = null
    private var cookies: CookieManager? = null
    private var storage: WebStorage? = null
    private var accept = true
    val isolated get() = WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE)

    // Called before touching settings or loading the first URL.
    fun configure(view: WebView, privateTab: Boolean, thirdParty: Boolean) {
        if (privateTab && WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE)) {
            val session = name ?: (PREFIX + UUID.randomUUID())
            WebViewCompat.setProfile(view,session)
            name=session
            val profile=WebViewCompat.getProfile(view)
            cookies=profile.cookieManager
            storage=profile.webStorage
            cookies!!.setAcceptCookie(accept)
            cookies!!.setAcceptThirdPartyCookies(view,thirdParty)
        } else CookieManager.getInstance().setAcceptThirdPartyCookies(view,thirdParty)
    }

    fun downloadCookie(url: String, privateTab: Boolean): String? {
        if (!accept) return null
        val manager = if (privateTab) cookies else CookieManager.getInstance()
        return manager?.getCookie(url)
    }

    fun setCookies(enabled: Boolean) {
        accept=enabled
        CookieManager.getInstance().setAcceptCookie(enabled)
        cookies?.setAcceptCookie(enabled)
    }

    fun setThirdParty(view: WebView, privateTab: Boolean, enabled: Boolean) {
        val manager=if (privateTab) cookies else null
        (manager ?: CookieManager.getInstance()).setAcceptThirdPartyCookies(view,enabled)
    }

    fun clearAll() {
        CookieManager.getInstance().removeAllCookies(null)
        WebStorage.getInstance().deleteAllData()
        clearSession()
    }

    private fun clearSession() {
        cookies?.removeAllCookies(null)
        storage?.deleteAllData()
    }

    fun end() {
        val session=name ?: return
        name=null
        clearSession()
        cookies=null
        storage=null
        delete(session)
    }

    companion object {
        private const val PREFIX="gribble-no-history-"
        private val owned=Regex(PREFIX+"[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}")
        private var cleaned=false

        // ProfileStore may defer deletion until the process no longer has a
        // loaded profile. Never open it again to inspect it during cleanup.
        private fun delete(name: String) {
            if (!WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE)) return
            try { ProfileStore.getInstance().deleteProfile(name) }
            catch (_: IllegalStateException) { /* Retry on the next cold start. */ }
        }

        fun cleanPreviousSessions() {
            if (cleaned || !WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE)) return
            cleaned=true
            ProfileStore.getInstance().allProfileNames.filter(owned::matches).forEach(::delete)
        }
    }
}
