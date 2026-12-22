package org.gribble.browser

import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Paint
import android.graphics.pdf.PdfDocument
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.PixelCopy
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.nativeWebsiteSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.renderercheck.LiveSurface
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

internal fun pdfFixture(): ByteArray = PdfDocument().let { pdf ->
    val page = pdf.startPage(PdfDocument.PageInfo.Builder(300,420,1).create())
    val paint = Paint()
    page.canvas.drawColor(Color.WHITE)
    paint.color = Color.BLACK
    page.canvas.drawRect(15f,15f,140f,405f,paint)
    paint.color = Color.RED
    page.canvas.drawRect(140f,15f,160f,405f,paint)
    pdf.finishPage(page)
    try { ByteArrayOutputStream().also { pdf.writeTo(it) }.toByteArray() } finally { pdf.close() }
}

internal fun nativePdfChecks(prefs: UserSettings, view: LiveSurface, origin: String, ui: (() -> Unit) -> Unit) {
    val seed = prefs.nativeWebsiteSettings()
    val options = JSONObject(AppearancePolicy.defaults).put("detectDarkTheme",false)
    options.getJSONObject("theme").put("mode",1).put("engine","dynamicTheme")
    seed.getJSONObject("content").put("enableForceDark",true).put("forceDarkPerHost",JSONObject()).put("forceDarkOptions",options)
    fun style(enabled: Boolean) = ui {
        options.put("enableForPDF",enabled)
        check(view.applyPageStyle(websiteStyle(seed),true))
    }
    val frame = Bitmap.createBitmap(400,640,Bitmap.Config.ARGB_8888)
    fun expect(dark: Boolean) {
        val until = SystemClock.elapsedRealtime()+18000
        val done = LinkedBlockingQueue<Int>()
        do {
            SystemClock.sleep(220)
            PixelCopy.request(view,frame,{done.offer(it)},Handler(Looper.getMainLooper()))
            val result = done.poll(3,TimeUnit.SECONDS)
            if (result == PixelCopy.ERROR_SOURCE_NO_DATA) continue
            check(result == PixelCopy.SUCCESS) { "PixelCopy failed $result" }
            // Require the fixture's red stripe with contrasting black and white panels.
            val count = (100 until 520 step 8).count { y ->
                val left=Color.green(frame.getPixel(110,y))
                val right=Color.green(frame.getPixel(290,y))
                val center=frame.getPixel(200,y)
                (if (dark) left>180 && right<70 else left<70 && right>180) &&
                    Color.red(center)>Color.green(center)+70
            }
            if (count>15) {
                android.util.Log.i("GribbleCheck","PDF dark=$dark matched $count rows")
                return
            }
        } while (SystemClock.elapsedRealtime()<until)
        view.context.cacheDir.resolve("pdf-failed.png").outputStream().use { frame.compress(Bitmap.CompressFormat.PNG,100,it) }
        error("Missing rendered PDF dark=$dark")
    }
    try {
        style(false)
        ui { view.navigate("$origin/document") }
        expect(false)
        style(true)
        expect(true)
        style(false)
        expect(false)
    } finally { frame.recycle() }
}
