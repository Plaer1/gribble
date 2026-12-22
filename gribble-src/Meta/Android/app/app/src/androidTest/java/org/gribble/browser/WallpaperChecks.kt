package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import android.view.MotionEvent
import androidx.core.view.allViews
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.shared.SceneView
import java.net.InetAddress
import java.net.ServerSocket

internal fun Instrumentation.wallpaperChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    lateinit var model: BrowserModel
    fun scene() = activity.window.decorView.allViews.filterIsInstance<SceneView>().firstOrNull { it.isShown }
    fun await(label: String, timeout: Long = 4000, checkNow: () -> Boolean) {
        val end = SystemClock.elapsedRealtime()+timeout
        while (SystemClock.elapsedRealtime() < end) {
            var ok = false
            ui { ok = checkNow() }
            if (ok) return
            SystemClock.sleep(70)
        }
        ui { error("$label ${model.activeTab} started=${model.engine.loadingSince(model.activeTabId)} scene=${scene()}") }
    }
    fun tap(x: Float,y: Float) {
        val t = SystemClock.uptimeMillis()
        for (what in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
            val event = MotionEvent.obtain(t,SystemClock.uptimeMillis(),what,x,y,0)
            try { sendPointerSync(event) } finally { event.recycle() }
        }
    }
    try {
        ui {
            model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.loadingWallpaper = true
            model.settings.background = """{"pattern":"clanker-emoji-drift","enabled":true,"size":1.8,"intensity":0.8,"controls":{},"lowMotion":true,"baseColor":"#294361"}"""
            model.updateForceDark(false)
            model.newTab("",false)
        }
        for (native in listOf(false,true)) {
            if (native) {
                ui { model.openNativeTab() }
                await("native ready",18000) { model.engine.nativeTab?.ready == true }
            }
            for (action in listOf("tap","stop","timeout")) {
                ServerSocket(0,10,InetAddress.getByName("127.0.0.1")).use { socket ->
                    val label = "native=$native $action"
                    ui {
                        check(model.activeTab?.native == native)
                        model.settings.loadingWallpaper = action != "stop"
                        check(model.engine.load("https://127.0.0.1:${socket.localPort}/",model.activeTabId))
                    }
                    await("$label pending") { model.engine.loadingSince(model.activeTabId)!=null && model.isLoading }
                    if (action=="stop") {
                        SystemClock.sleep(650)
                        ui { check(scene()==null); model.settings.loadingWallpaper = true }
                    }
                    await("$label visible") { scene()?.width?.let { it > 100 } == true }
                    SystemClock.sleep(1100)
                    val location = IntArray(2)
                    var width = 0
                    var height = 0
                    ui {
                        val view = requireNotNull(scene())
                        view.getLocationOnScreen(location)
                        width = view.width
                        height = view.height
                    }
                    val image = requireNotNull(uiAutomation.takeScreenshot())
                    try {
                        if (action == "timeout") activity.cacheDir.resolve("loading-$native.png").outputStream().use {
                            check(image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it))
                        }
                        var base = 0
                        var ink = 0
                        for (x in location[0]+10 until location[0]+width-10 step 5)
                            for (y in location[1]+10 until location[1]+height-10 step 5) {
                                val c = image.getPixel(x,y)
                                if (c == 0xff294361.toInt()) base++
                                if (android.graphics.Color.red(c) > 65) ink++
                            }
                        check(base > 2000 && ink > 40) { "$label backdrop=$base art=$ink" }
                    } finally { image.recycle() }
                    if (action=="tap") tap(location[0]+width/2f,location[1]+height/2f)
                    if (action=="stop") ui { model.stop() }
                    await("$label cleared",if(action=="timeout") 5000 else 1500) {
                        scene()==null && model.engine.loadingSince(model.activeTabId)==null
                    }
                    ui {
                        if (action!="stop") check(model.isLoading)
                        model.stop()
                    }
                }
                SystemClock.sleep(400)
            }
        }
    } finally { ui { activity.finish() } }
}
