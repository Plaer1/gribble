package org.gribble.browser

import android.app.Instrumentation
import android.os.SystemClock
import androidx.core.view.allViews
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.shared.SceneView
import org.gribble.renderercheck.KitchenPack
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun Instrumentation.kitchenChecks(activity: MainActivity, ui: (() -> Unit) -> Unit) {
    val pack = requireNotNull(KitchenPack.get(activity))
    val count = pack.size()
    val home = Files.createTempDirectory(activity.cacheDir.toPath(), "artwork").toFile()
    try {
        val files = (1..2).map {
            val dir = home.resolve("session-$it")
            val file = dir.resolve("share/Lagom/ladybird/about-pages/newtab/emoji-assets/notomoji.pack")
            file.parentFile!!.mkdirs()
            pack.install(activity,dir) { false }
            check(file.isFile)
            file
        }
        check(Files.isSameFile(files.first().toPath(), files.last().toPath()))
        java.io.RandomAccessFile(files.first(),"r").use { file ->
            fun offset(i: Int): Int {
                if (i == 0) return 0
                file.seek(8L + 4L*i)
                return Integer.reverseBytes(file.readInt())
            }
            for (seed in listOf(0L, count/2L, count-1L, 0xffffffffL)) {
                val index = (seed % count).toInt()
                val start = offset(index)
                val expected = ByteArray(offset(index+1)-start)
                file.seek(12L+count*4L+start)
                file.readFully(expected)
                check(pack.image(seed).contentEquals(expected))
            }
        }
        ui {
            val model = ViewModelProvider(activity)[BrowserModel::class.java]
            model.settings.background = """{"pattern":"clanker-emoji-drift","enabled":true,"baseColor":"#241634","intensity":0.85,"size":1.4,"lowMotion":true,"controls":{"clanker-emoji-drift":{"useOneEmojiPool":false,"emojiKitchenLikelihood":100}}}"""
            model.newTab("",gribble=false)
        }
        var actual = ""
        val end = SystemClock.elapsedRealtime()+20000
        while (SystemClock.elapsedRealtime()<end) {
            val done = CountDownLatch(1)
            ui {
                val scene = activity.window.decorView.allViews.filterIsInstance<SceneView>().firstOrNull { it.isShown }
                if (scene == null) done.countDown()
                else scene.evaluateJavascript("""(() => {
                    if (!window.effect) return "waiting";
                    if (!window.probe) {
                        window.probe=new Image();
                        probe.src="https://scene.invalid/pack/4294967295.webp";
                    }
                    const requests=performance.getEntriesByType("resource").filter(r=>r.name.includes("/pack/"));
                    return probe.naturalWidth>0 && requests.length>2 ? "ok" : [probe.complete,probe.naturalWidth,requests.length];
                })()""") { actual=it; done.countDown() }
            }
            check(done.await(4,TimeUnit.SECONDS))
            if (actual=="\"ok\"") break
            SystemClock.sleep(180)
        }
        check(actual=="\"ok\"") { "Kitchen image requests $actual" }
        SystemClock.sleep(1600)
        val image = requireNotNull(uiAutomation.takeScreenshot())
        try {
            activity.cacheDir.resolve("kitchen-dashboard.png").outputStream().use {
                image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { image.recycle() }
    } finally {
        home.deleteRecursively()
        ui { activity.finish() }
    }
}
