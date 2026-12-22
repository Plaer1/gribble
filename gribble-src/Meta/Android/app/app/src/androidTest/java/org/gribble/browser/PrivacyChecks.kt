package org.gribble.browser

import android.app.Instrumentation
import android.view.KeyEvent
import android.content.Intent
import android.net.Uri
import android.webkit.PermissionRequest
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.*
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.pages.HistoryRange
import java.time.ZonedDateTime

private class Capture(val originUrl: String, vararg val names: String) : PermissionRequest() {
    var denied = false
    override fun getOrigin(): Uri = Uri.parse(originUrl)
    override fun getResources(): Array<String> = names.toList().toTypedArray()
    override fun deny() { denied = true }
    override fun grant(resources: Array<String>) = error("Unexpected capture")
}

internal fun Instrumentation.privacyChecks(ui: (() -> Unit) -> Unit) {
    val now = ZonedDateTime.parse("2026-03-08T03:30:00-04:00[America/New_York]")
    val cutoff = HistoryRange.Hour.start(now)
    check(cutoff - HistoryRange.FourHours.start(now) == 10800000L)
    check(cutoff - HistoryRange.Today.start(now) == 5400000L)
    check(HistoryRange.All.start(now) == Long.MIN_VALUE)
    val origin = "https://fixture.invalid"
    check(httpsOrigin("https://FIXTURE.invalid:443/path") == origin)
    check(httpsOrigin("http://fixture.invalid") == null && httpsOrigin("$origin:8443") != origin)
    val activity = startActivitySync(Intent(targetContext,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    try {
        lateinit var model: BrowserModel
        lateinit var view: android.webkit.WebView
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.newTab("",false)
            view = model.engine.webViewForTab(model.activeTabId)!!
            val client = view.webViewClient
            view.webViewClient = object : android.webkit.WebViewClient() {
                override fun shouldInterceptRequest(v: android.webkit.WebView, r: android.webkit.WebResourceRequest) =
                    android.webkit.WebResourceResponse("text/html","utf-8","<style>body{background:#1761aa}</style><p>Permission fixture</p>".byteInputStream())
                override fun onPageStarted(v: android.webkit.WebView,url: String,icon: android.graphics.Bitmap?) =
                    client.onPageStarted(v,url,icon)
                override fun onPageFinished(v: android.webkit.WebView,url: String) = client.onPageFinished(v,url)
            }
            model.engine.load("$origin/",model.activeTabId)
            val settings = model.settings
            val camera = setOf(Sensor.Camera)
            settings.siteDecisions = "{}"
            settings.blockedSensors = ""
            check(settings.policy(origin,camera,false) == "ask")
            settings.setDecision(origin,camera,"allow")
            check(UserSettings(activity).policy(origin,camera,false) == "allow")
            check(settings.policy(origin,camera,true) == "ask")
            check(settings.policy(origin,camera + Sensor.Microphone,false) == "ask")
            Sensor.Camera.setBlocked(settings,true)
            check(settings.policy(origin,camera,false) == "block")
            Sensor.Camera.setBlocked(settings,false)
            settings.setDecision(origin,camera,"ask")
            model.library.addHistory("older","$origin/older",cutoff-1)
            model.library.addHistory("boundary","$origin/boundary",cutoff)
            model.noteClosedTab("$origin/older",cutoff-1)
            model.noteClosedTab("$origin/boundary",cutoff)
            model.clearHistory(cutoff)
            check(LibraryStore(activity).history.map { it.url } == listOf("$origin/older"))
            check(model.canReopenClosedTab)
            model.clearHistory()
            check(!model.canReopenClosedTab && LibraryStore(activity).history.isEmpty())
        }
        var ready = false
        repeat(300) {
            if (!ready) {
                Thread.sleep(100)
                ui { ready = view.isShown && view.progress == 100 && httpsOrigin(view.url) == origin }
            }
        }
        ui { check(ready) { "Fixture shown=${view.isShown} progress=${view.progress} url=${view.url?.take(64)}" } }
        val measured = java.util.concurrent.CountDownLatch(1)
        var metrics: String? = null
        ui {
            view.evaluateJavascript(org.gribble.browser.ui.shared.PAGE_TIMING) {
                metrics = org.gribble.browser.ui.shared.timingLabel(it)
                measured.countDown()
            }
        }
        check(measured.await(5,java.util.concurrent.TimeUnit.SECONDS) && metrics != null) {
            "No navigation timing for the local HTTPS fixture"
        }
        ui {
            model.settings.cyclePreview=true
            model.tabControls.capture()
            val tab=model.activeTab!!
            val image=checkNotNull(model.tabControls.preview(tab))
            check(image.width==320)
            check(image.getPixel(120,95)==android.graphics.Color.rgb(23,97,170)) {
                "Snapshot sample " + Integer.toHexString(image.getPixel(120,95))
            }
            check(model.tabControls.preview(tab.copy(isPrivate=true))==null)
            model.tabControls.clearPreviews()
            check(model.tabControls.preview(tab)==null)
            val client = view.webChromeClient!!
            val access = model.engine.access
            val video = PermissionRequest.RESOURCE_VIDEO_CAPTURE
            val wrong = Capture("$origin:8443",video)
            client.onPermissionRequest(wrong)
            check(wrong.denied)
            val unknown = Capture(origin,video,"unsupported")
            client.onPermissionRequest(unknown)
            check(unknown.denied)
            val withdrawn = Capture(origin,video)
            client.onPermissionRequest(withdrawn)
            check(access.pending?.token === withdrawn)
            client.onPermissionRequestCanceled(withdrawn)
            check(access.pending == null && !withdrawn.denied)
            var locationDenied = false
            client.onGeolocationPermissionsShowPrompt(origin) { _, allow, store -> locationDenied = !allow && !store }
            check(access.pending?.sensors == setOf(Sensor.Location))
            view.webViewClient.onPageStarted(view,"$origin/other",null)
            check(locationDenied && access.pending == null)
            val media = Capture(origin,video,PermissionRequest.RESOURCE_AUDIO_CAPTURE)
            client.onPermissionRequest(media)
            check(access.pending?.sensors == setOf(Sensor.Camera,Sensor.Microphone))
            model.newTab("",false)
            check(media.denied && access.pending == null)
            val current=model.activeTabId
            model.settings.showCycler=true
            model.settings.cycleOrder="tab-order"
            fun ctrlTab(shift: Boolean) = activity.window.callback.dispatchKeyEvent(KeyEvent(1,1,KeyEvent.ACTION_DOWN,
                KeyEvent.KEYCODE_TAB,0,KeyEvent.META_CTRL_ON or (if (shift) KeyEvent.META_SHIFT_ON else 0)))
            check(ctrlTab(false) && model.tabControls.keyboard && model.activeTabId==current)
            check(activity.window.callback.dispatchKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN,KeyEvent.KEYCODE_ESCAPE)))
            check(!model.tabControls.keyboard && model.activeTabId==current)
            check(ctrlTab(true) && model.tabControls.highlight==tab.id)
            check(activity.window.callback.dispatchKeyEvent(KeyEvent(KeyEvent.ACTION_UP,KeyEvent.KEYCODE_CTRL_LEFT)))
            check(model.activeTabId==tab.id && model.tabControls.cycle.isEmpty())
        }
        weatherChecks(activity,ui)
        mediaChecks(model,ui)
        isolationChecks(model,ui)
    } finally {
        ui { activity.finish() }
        waitForIdleSync()
    }
}
