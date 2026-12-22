package org.gribble.browser

import android.graphics.Bitmap
import android.graphics.Color
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.PixelCopy
import org.gribble.renderercheck.LiveSurface
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

internal fun expectNativeDrift(view: LiveSurface, visible: Boolean, starfield: Boolean = false) {
    val frame = Bitmap.createBitmap(180,320,Bitmap.Config.ARGB_8888)
    val result = LinkedBlockingQueue<Int>()
    val handler = Handler(Looper.getMainLooper())
    val deadline = SystemClock.elapsedRealtime()+8000
    var base = 0
    var ink = 0
    try {
        do {
            SystemClock.sleep(300)
            PixelCopy.request(view,frame,{ result.offer(it) },handler)
            check(result.poll(3,TimeUnit.SECONDS)==PixelCopy.SUCCESS)
            base = 0
            ink = 0
            // The bottom three quarters of the fixture are empty.
            for (y in 80 until 320) for (x in 5 until 175) {
                val c = frame.getPixel(x,y)
                val red = Color.red(c)
                val green = Color.green(c)
                val blue = Color.blue(c)
                // The effect shades its base. Distinguish purple from the plain gray page
                // and require saturated artwork in addition to the wallpaper tint.
                if (red in 30..65 && green < 30 && blue in 38..80 && blue-green > 20 && red-green > 15) base++
                if (maxOf(red,green,blue) > 130 && maxOf(red,green,blue)-minOf(red,green,blue) > 50) ink++
            }
            val matches = when {
                starfield -> base > 14000 && ink > 20
                visible -> base > 14000 && ink > 500
                else -> base < 100 && ink < 50
            }
            if (matches) {
                if (visible) view.context.cacheDir.resolve("bars-scene-$starfield.png").outputStream().use {
                    frame.compress(Bitmap.CompressFormat.PNG,100,it)
                }
                android.util.Log.i("GribbleCheck","Background starfield=$starfield visible=$visible base=$base ink=$ink")
                return
            }
        } while (SystemClock.elapsedRealtime() < deadline)
        view.context.cacheDir.resolve("bars-drift.png").outputStream().use {
            frame.compress(Bitmap.CompressFormat.PNG,100,it)
        }
        error("Background starfield=$starfield expected visible=$visible base=$base ink=$ink")
    } finally { frame.recycle() }
}
