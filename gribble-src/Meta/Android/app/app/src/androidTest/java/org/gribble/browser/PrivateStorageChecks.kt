package org.gribble.browser

import android.app.Activity
import android.os.SystemClock
import java.io.File
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit.SECONDS
import java.util.concurrent.TimeUnit.MILLISECONDS
import kotlin.concurrent.thread
import org.gribble.browser.data.*
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.renderercheck.LiveSurface
import org.gribble.renderercheck.RenderActivity
import org.json.JSONObject

internal val storageFixture = """<!doctype html><body style="background:white">Storage
    <script>
    const key=location.pathname.split('-')[1];
    const before=document.cookie+'|'+localStorage.getItem('test');
    document.cookie='test='+key+'; Secure; Path=/';
    localStorage.setItem('test',key);
    const after=document.cookie+'|'+localStorage.getItem('test');
    setInterval(()=>{
        const styled=!!getComputedStyle(document.documentElement).getPropertyValue('--gribble-appearance-text');
        document.title=location.pathname+' '+before+' '+after+' '+styled+' '+innerWidth;
    },90)
    </script>""".toByteArray()

internal fun privateStorageChecks(activity: Activity, regular: LiveSurface, origin: String, certificate: String,
                                  results: LinkedBlockingQueue<String>, ui: (() -> Unit) -> Unit) {
    fun expect(key: String, before: String, dark: Boolean?=null, width: Int?=null): Int {
        val end = SystemClock.elapsedRealtime()+12000
        var last = ""
        while (SystemClock.elapsedRealtime()<end) {
            val line = results.poll(250,MILLISECONDS) ?: continue
            if (!line.startsWith("/storage-$key ")) continue
            last = line
            check(line.startsWith("/storage-$key $before test=$key|$key ")) { line }
            val actual = line.substringAfterLast(' ').toInt()
            if ((dark==null || line.endsWith(" $dark $actual")) && (width==null || kotlin.math.abs(width-actual)<=2)) return actual
        }
        error("Storage fixture $key expected dark=$dark width=$width, last=$last")
    }
    ui { regular.navigate("$origin/storage-regular") }
    expect("regular","|null")
    val home = Files.createTempDirectory(activity.cacheDir.toPath(),"playback-private-").toFile()
    lateinit var view: LiveSurface
    var hub: Process? = null
    ui {
        view = LiveSurface(activity) { _,title,_,_,_,_ ->
            if (title.startsWith("/storage-")) results.offer(title)
        }
        activity.setContentView(view)
    }
    try {
        val launch = ProcessBuilder(File(activity.applicationInfo.nativeLibraryDir,"libladybird-hub.so").path,
            "--new-window","--private","--headless=manual","--force-cpu-painting","--window-width=400","--window-height=800","about:blank")
        launch.environment()["GRIBBLE_ANDROID_VIEWPORT"]="1"
        launch.environment()["GRIBBLE_ANDROID_PRIVATE"]="1"
        view.prepare(home)
        RenderActivity.prepareRuntime(activity,home,launch,home.resolve("hub.log")) { false }
        activity.configureWebsiteLaunch(launch,home)
        home.resolve("issuers.pem").writeText(certificate)
        val process = launch.start()
        hub=process
        val ready = CountDownLatch(1)
        thread { view.pump(process) { ready.countDown() } }
        check(ready.await(8,SECONDS))
        val prefs=UserSettings(activity)
        ui {
            prefs.darkEnabled=false
            prefs.darkOptions=JSONObject(AppearancePolicy.defaults).put("detectDarkTheme",false).toString()
            prefs.darkOverrides="{}"
            prefs.defaultZoom="100"
            prefs.siteTextSizes="{}"
            check(view.applyPageStyle(prefs.liveWebsiteStyle(true),true))
            view.navigate("$origin/storage-secret")
        }
        val initial=expect("secret","|null",false)
        ui {
            prefs.setDarkChoice("127.0.0.1",true,true)
            prefs.setTextSize("127.0.0.1",true,150)
            check(view.applyPageStyle(prefs.liveWebsiteStyle(true),true))
        }
        expect("secret","|null",true,initial*2/3)
        ui {
            prefs.forgetPrivateAppearance()
            check(view.applyPageStyle(prefs.liveWebsiteStyle(true),true))
        }
        expect("secret","|null",false,initial)
        ui { view.navigate("$origin/storage-again") }
        expect("again","test=secret|secret")
        checkClear(view,true,true,ui)
        ui { view.navigate("$origin/storage-privateclear") }
        expect("privateclear","|null")
        val file=home.resolve("XDG_CONFIG_HOME/Ladybird/Settings.json")
        check(!file.readText().contains("127.0.0.1"))
    } finally {
        ui { view.stop(); activity.setContentView(regular) }
        hub?.let { if (!it.waitFor(2,SECONDS)) it.destroyForcibly() }
        NativePageActivity.removeSession(home)
    }
    ui { regular.navigate("$origin/storage-return") }
    expect("return","test=regular|regular")
    checkClear(regular,false,true,ui)
    ui { regular.navigate("$origin/storage-cacheonly") }
    expect("cacheonly","test=return|return")
    Thread.sleep(1200)
    checkClear(regular,true,false,ui,System.currentTimeMillis())
    ui { regular.navigate("$origin/storage-older") }
    expect("older","test=cacheonly|cacheonly")
    checkClear(regular,true,false,ui,System.currentTimeMillis()-3600000)
    ui { regular.navigate("$origin/storage-timed") }
    expect("timed","|null")
    checkClear(regular,true,false,ui)
    ui { regular.navigate("$origin/storage-cleared") }
    expect("cleared","|null")
}
