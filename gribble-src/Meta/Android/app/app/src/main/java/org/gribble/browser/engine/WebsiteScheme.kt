package org.gribble.browser.engine

import android.content.Context
import android.content.res.Configuration
import android.view.ContextThemeWrapper
import android.webkit.WebView

internal fun Context.websiteTheme(scheme: String): Int {
    val night = resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK
    val dark = scheme == "dark" || (scheme == "system" && night == Configuration.UI_MODE_NIGHT_YES)
    return if (dark) android.R.style.Theme_Material_NoActionBar else android.R.style.Theme_Material_Light_NoActionBar
}

internal class WebsiteContext(context: Context, scheme: String) :
    ContextThemeWrapper(context,context.websiteTheme(scheme)) {
    private var current = context.websiteTheme(scheme)
    fun applyScheme(view: WebView, scheme: String) {
        val next = baseContext.websiteTheme(scheme)
        if (next == current) return
        current = next
        setTheme(next)
        view.dispatchConfigurationChanged(Configuration(resources.configuration))
    }
}
