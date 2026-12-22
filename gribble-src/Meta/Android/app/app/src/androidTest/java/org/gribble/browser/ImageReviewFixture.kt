package org.gribble.browser

import android.graphics.Bitmap
import android.webkit.*
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel

/** Manual emulator fixture. Review and cancel an upload without contacting a search service. */
internal fun imageReviewFixture(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    val bytes = java.io.ByteArrayOutputStream().apply {
        val bitmap = Bitmap.createBitmap(320,200,Bitmap.Config.ARGB_8888)
        val canvas = android.graphics.Canvas(bitmap)
        canvas.drawColor(0xff253047.toInt())
        val ink = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG)
        ink.color = 0xffffc342.toInt()
        canvas.drawCircle(160f,95f,56f,ink)
        ink.color = 0xff72cace.toInt()
        canvas.drawRect(0f,132f,320f,200f,ink)
        bitmap.compress(Bitmap.CompressFormat.PNG,100,this)
        bitmap.recycle()
    }.toByteArray()
    ui {
        model = ViewModelProvider(activity)[BrowserModel::class.java]
        val prefs = model.settings
        val fixture = Provider("custom:review","Local test","testreverse","https://engine.invalid/?q=%s",
            image=ImageSearch("https://engine.invalid/upload","file={{imageDataBase64}}"))
        prefs.saveCatalog(prefs.catalogProviders()+fixture)
        prefs.imageEngine=fixture.key
        model.newTab("",true)
        val view = requireNotNull(model.engine.webViewForTab(model.activeTabId))
        val original = view.webViewClient
        view.webViewClient = object : WebViewClient() {
            override fun onPageStarted(v: WebView,u: String,b: Bitmap?) = original.onPageStarted(v,u,b)
            override fun onPageFinished(v: WebView,u: String) = original.onPageFinished(v,u)
            override fun shouldInterceptRequest(v: WebView,r: WebResourceRequest) =
                if (r.url.path=="/sun.png") WebResourceResponse("image/png",null,bytes.inputStream())
                else WebResourceResponse("text/html","UTF-8",
                    "<meta name='viewport' content='width=device-width'><img style='width:100%' src='/sun.png'>".byteInputStream())
        }
        model.engine.load("https://photo.invalid/review",model.activeTabId)
    }
    Thread.sleep(90000)
}
