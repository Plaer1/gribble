package org.gribble.browser

import android.content.Context
import org.gribble.browser.engine.WebsiteContext
import android.webkit.WebView
import android.webkit.WebViewClient
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun websiteSchemeChecks(context: Context, ui: (() -> Unit) -> Unit) {
    for (dark in listOf(false,true)) {
        var observed = ""
        val done = CountDownLatch(1)
        lateinit var view: WebView
        ui {
            val themed = WebsiteContext(context, if (dark) "dark" else "light")
            view = WebView(themed)
            view.settings.javaScriptEnabled = true
            view.webViewClient = object : WebViewClient() {
                override fun onPageFinished(v: WebView, url: String) {
                    v.evaluateJavascript("matchMedia('(prefers-color-scheme: dark)').matches") { observed=it; done.countDown() }
                }
            }
            view.loadDataWithBaseURL("https://scheme.invalid/","<!doctype html><meta name=color-scheme content='light dark'>","text/html","utf-8",null)
        }
        try {
            check(done.await(10,TimeUnit.SECONDS))
            android.util.Log.i("SchemeCheck","dark=$dark observed=$observed")
            check(observed == dark.toString())
            val changed = CountDownLatch(1)
            ui {
                (view.context as WebsiteContext).applyScheme(view, if (dark) "light" else "dark")
                view.evaluateJavascript("matchMedia('(prefers-color-scheme: dark)').matches") { observed=it; changed.countDown() }
            }
            check(changed.await(10,TimeUnit.SECONDS))
            android.util.Log.i("SchemeCheck","changed expected=${!dark} observed=$observed")
            check(observed == (!dark).toString())
        } finally { ui { view.destroy() } }
    }
}
