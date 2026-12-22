package org.gribble.browser

import android.content.Context
import android.webkit.*
import org.gribble.browser.data.*
import org.gribble.browser.engine.*
import org.gribble.browser.ui.pages.DataRemoval
import org.gribble.browser.ui.pages.HistoryRange
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun privacyBridgeChecks(context: Context, ui: (() -> Unit) -> Unit) {
    with(UserSettings(context)) {
        val initial = automaticConnections
        val checks = allowDataChecks
        automaticConnections = false
        allowDataChecks = true
        check(!canCheckDarkData && allowDataChecks)
        automaticConnections = true
        check(canCheckDarkData)
        allowDataChecks = checks
        automaticConnections = initial
    }
    websiteLanguageChecks(UserSettings(context))
    websiteSchemeChecks(context,ui)
    val valid = DataRemoval.fromEditor("review-data/today/1100")!!
    check(valid.history && valid.downloads && valid.range == HistoryRange.Today)
    val timed = DataRemoval.fromEditor("review-data/lastHour/0010")!!
    check(timed.range == HistoryRange.Hour && timed.storage && !timed.cache && !timed.downloads && !timed.history)
    val mixed = DataRemoval.fromEditor("review-data/today/1001")!!
    check(mixed.range == HistoryRange.Today && mixed.cache && !mixed.storage && mixed.history)
    for (bad in listOf("today/1021","all/0000","other/1111","lastHour/00100","all/1"))
        check(DataRemoval.fromEditor("review-data/$bad") == null)
    val store = context.getSharedPreferences("gribble_library",0)
    val saved = store.getString("downloads", null)
    try {
        val rows = JSONArray()
        for (id in 1..3) {
            val row = JSONObject().put("id",id).put("fileName","sample").put("uri","content://fixture")
                .put("status","done").put("bytes",10)
            if (id > 1) row.put("createdAtMs",id)
            rows.put(row)
        }
        store.edit().putString("downloads",rows.toString()).commit()
        LibraryStore(context).clearDownloads(3)
        check(LibraryStore(context).downloads.map { it.id } == listOf(1L,2L))
        LibraryStore(context).clearDownloads()
        check(LibraryStore(context).downloads.isEmpty())
    } finally {
        store.edit().putString("downloads", saved).commit()
    }
    for (privateTab in listOf(false,true)) {
        val sessions = SessionStorage()
        val signal = PrivacySignal()
        lateinit var view: WebView
        ui {
            view = WebView(context)
            sessions.configure(view,privateTab,false)
            view.settings.javaScriptEnabled = true
        }
        try {
            for ((enabled,languages) in listOf(true to "fr-CA,fr,ja", false to "ja,fr", true to "", false to "")) {
                val done = CountDownLatch(1)
                var header: String? = null
                var preferred: String? = null
                var exposed = ""
                ui {
                    signal.configure(view,enabled,languages)
                    view.webViewClient = object : WebViewClient() {
                        override fun shouldInterceptRequest(v: WebView, r: WebResourceRequest): WebResourceResponse {
                            if (r.isForMainFrame) header = r.requestHeaders.entries.firstOrNull { it.key.equals("Sec-GPC",true) }?.value
                            if (r.isForMainFrame) preferred = r.requestHeaders.entries.firstOrNull { it.key.equals("Accept-Language",true) }?.value
                            return WebResourceResponse("text/html","utf-8",
                                "<script>window.early = [navigator.globalPrivacyControl === true, navigator.language, navigator.languages.join(',')].join('|')</script>".byteInputStream())
                        }
                        override fun onPageFinished(v: WebView, url: String) {
                            v.evaluateJavascript("window.early") { exposed=it; done.countDown() }
                        }
                    }
                    signal.navigate(view,"https://gpc.invalid/$enabled/${languages.length}")
                }
                check(done.await(10,TimeUnit.SECONDS))
                android.util.Log.i("GpcCheck","profile=${profileHeadersSupported()} enabled=$enabled header=$header languageOverride=${languages.isNotEmpty()} private=$privateTab")
                check(header == (if (enabled) "1" else null)) { "GPC enabled=$enabled header=$header" }
                val fields = org.json.JSONTokener(exposed).nextValue().toString().split('|')
                check(fields.first() == enabled.toString())
                if (languages.isNotEmpty()) {
                    check(preferred == languages) { "Expected $languages, received $preferred" }
                    check(fields[1] == languages.substringBefore(',') && fields[2] == languages)
                } else {
                    check(preferred !in listOf("fr-CA,fr,ja","ja,fr") && fields[2] !in listOf("fr-CA,fr,ja","ja,fr"))
                }
            }
        } finally {
            ui { view.destroy(); sessions.end() }
        }
    }
}
