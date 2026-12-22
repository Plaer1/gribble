package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import java.io.File
import java.net.InetAddress
import java.nio.file.Files
import java.security.KeyStore
import java.util.Base64
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit.SECONDS
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import kotlin.concurrent.thread
import org.gribble.browser.data.*
import org.gribble.browser.engine.*
import org.gribble.renderercheck.LiveSurface
import org.gribble.renderercheck.RenderActivity

// Run with check-native-playback.sh on a disposable emulator. Only this test
// process trusts the short-lived loopback certificate.
internal fun Instrumentation.nativePlaybackChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val store = KeyStore.getInstance("PKCS12")
    val password = "loopback".toCharArray()
    app.cacheDir.resolve("playback.p12").inputStream().use { store.load(it,password) }
    val manager = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm())
    manager.init(store,password)
    val tls = SSLContext.getInstance("TLS")
    tls.init(manager.keyManagers,null,null)
    val video = context.assets.open("red-with-second-in-gray-64x36.webm").use { Base64.getEncoder().encodeToString(it.readBytes()) }
    val html = """<!doctype html><title>Starting</title><body>
        <video muted playsinline src="data:video/webm;base64,$video"></video>
        <script>
        const audio=new Audio(), wave=new Uint8Array(8044), header=new DataView(wave.buffer);
        wave.set([82,73,70,70,0,0,0,0,87,65,86,69,102,109,116,32,16,0,0,0,1,0,1,0]);
        header.setUint32(4,8036,true);header.setUint32(24,8000,true);header.setUint32(28,8000,true);
        wave.set([1,0,8,0,100,97,116,97],32);header.setUint32(40,8000,true);wave.fill(128,44);
        for(let i=44;i<wave.length;i++) wave[i]=128+Math.round(2*Math.sin(i*2*Math.PI*440/8000));
        audio.loop=true;
        audio.src='data:audio/wav;base64,'+btoa(String.fromCharCode(...wave));
        const attempt=m=>m.play().then(async ()=>{
          for(let i=0;i<50 && m.currentTime<0.1;++i) await new Promise(resolve=>setTimeout(resolve,60));
          if(location.pathname!=='/5' || m!==audio) m.pause();
          if(m.currentTime<0.1) return 'stalled';
          if(m.tagName==='VIDEO' && (m.videoWidth!==64 || m.videoHeight!==36)) return 'size';
          return 'yes';
        },e=>e.name);
        Promise.all([attempt(document.querySelector('video')),attempt(audio)]).then(r=>{
          document.title=location.pathname+' '+navigator.languages.join(',')+' '+navigator.globalPrivacyControl+' '+r.join('/');
        });
        </script>""".toByteArray()
    val pdf = pdfFixture()
    val server = tls.serverSocketFactory.createServerSocket(0,8,InetAddress.getByName("127.0.0.1"))
    val origin = "https://127.0.0.1:${server.localPort}"
    val activity = startActivitySync(Intent(app,MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
    val home = Files.createTempDirectory(app.cacheDir.toPath(),"playback-").toFile()
    val results = LinkedBlockingQueue<String>()
    val windows = LinkedBlockingQueue<WindowReport>()
    val forms = LinkedBlockingQueue<ReceivedForm>()
    lateinit var view: LiveSurface
    var hub: Process? = null
    val events = LinkedBlockingQueue<Boolean>()
    val output = NativeAudio(app) { events.offer(it) }
    output.foreground = true
    try {
        thread(isDaemon=true) {
            while (!server.isClosed) {
                val socket = runCatching { server.accept() }.getOrNull() ?: break
                socket.use {
                    runCatching {
                        socket.soTimeout = 3500
                        val input = socket.getInputStream().bufferedReader()
                        val request = input.readLine()
                        val isPdf = request.startsWith("GET /document ")
                        val mime = if (isPdf) "application/pdf" else "text/html"
                        val cacheable = request.startsWith("GET /cache-")
                        val cachePolicy = if (cacheable) "public, max-age=3600" else "no-store"
                        val body = when {
                            request.startsWith("GET /scroll-bars ") -> "<!doctype html><title>/scroll-bars</title><body style='background:white;height:4000px'>Gribble scrollbars".toByteArray()
                            request.startsWith("GET /dns-") -> "<!doctype html><title>${request.split(' ')[1]}</title>".toByteArray()
                            cacheable -> cacheFixture(request.split(' ')[1])
                            request.startsWith("GET /sleep-") -> sleepFixture
                            isPdf -> pdf
                            request.startsWith("GET /storage-") -> storageFixture
                            request.startsWith("POST /search-") -> "<!doctype html><title>${request.split(' ')[1]}</title>".toByteArray()
                            request.startsWith("GET /window") -> windowFixture(request)
                            request.startsWith("GET /scheme ") -> schedulePage
                            request.startsWith("GET /monitor ") -> monitorPage
                            request.startsWith("POST /transfer ") -> transferBody
                            else -> html
                        }
                        var length = 0
                        var type = ""
                        while (true) {
                            val header = input.readLine()?.takeIf { it.isNotEmpty() } ?: break
                            if (header.startsWith("Content-Type:",true)) type = header.substringAfter(':').trim()
                            if (header.startsWith("Content-Length:",true))
                                length = header.substringAfter(':').trim().toInt()
                        }
                        if (request.startsWith("POST /search-")) {
                            check(length in 1..LiveSurface.MAX_FORM_BYTES)
                            val fields = CharArray(length)
                            var offset = 0
                            while (offset < length) {
                                val read = input.read(fields,offset,length-offset)
                                check(read > 0)
                                offset += read
                            }
                            forms.offer(ReceivedForm(request,type,String(fields)))
                        }
                        if (request.startsWith("POST /transfer ")) {
                            check(length in 1..65536)
                            repeat(length) { check(input.read() >= 0) }
                        }
                        val out = socket.getOutputStream()
                        out.write("HTTP/1.1 200 OK\r\nContent-Type: $mime\r\nContent-Length: ${body.size}\r\nCache-Control: $cachePolicy\r\nConnection: close\r\n\r\n".toByteArray())
                        out.write(body)
                        out.flush()
                    }
                }
            }
        }
        ui {
            view = LiveSurface(activity) { url, title, loading, back, _, window ->
                if (url=="$origin/document") android.util.Log.i("GribbleCheck","PDF $title loading=$loading")
                if (title.startsWith("/")) results.offer(title)
                if (url.startsWith("$origin/window")) windows.offer(WindowReport(url,title,loading,back,window))
            }
            activity.setContentView(view)
        }
        val prefs = UserSettings(app)
        prefs.javaScriptEnabled = true
        val launch = ProcessBuilder(File(app.applicationInfo.nativeLibraryDir,"libladybird-hub.so").path,
            "--headless=manual","--force-cpu-painting","--window-width=400","--window-height=800","about:blank")
        launch.environment()["GRIBBLE_ANDROID_VIEWPORT"]="1"
        view.prepare(home)
        RenderActivity.prepareRuntime(activity,home,launch,home.resolve("hub.log")) { false }
        app.configureWebsiteLaunch(launch,home)
        val cert = Base64.getMimeEncoder(64,byteArrayOf(10)).encodeToString(store.getCertificate("local").encoded)
        home.resolve("issuers.pem").writeText("-----BEGIN CERTIFICATE-----\n$cert\n-----END CERTIFICATE-----\n")
        output.prepare(home)
        val process = launch.start()
        hub = process
        val ready = CountDownLatch(1)
        thread { view.pump(process) { ready.countDown() } }
        check(ready.await(10,SECONDS))
        fun verify(index: Int, policy: String, exception: String, expected: String) {
            val privacy = index % 2 == 1
            val languages = if (privacy) "fr-CA,fr,en" else "en,fr"
            val done = CountDownLatch(1)
            ui {
                prefs.websiteLanguages = languages
                prefs.globalPrivacyControl = privacy
                prefs.autoplayPolicy = policy
                prefs.saveSite(origin,mapOf(MEDIA to exception))
                check(view.updateWebsitePreferences(prefs.websitePreferences().toString().toByteArray()) { if (it) done.countDown() })
            }
            check(done.await(8,SECONDS))
            ui { view.navigate("$origin/$index") }
            var result: String
            do {
                result = results.poll(12,SECONDS) ?: error("Playback $index timed out")
            } while (!result.startsWith("/$index "))
            check(result == "/$index $languages $privacy $expected") { "Playback result $result" }
        }
        nativeDnsChecks(tls,server.localPort,prefs,view,results,ui)
        nativeCacheChecks(home,prefs,view,origin,results,ui)
        val sleep = SleepFixtureChecks(activity,view,origin,results,ui)
        sleep.verify()
        nativePdfChecks(prefs,view,origin,ui)
        nativeFormChecks(view,origin,forms,results,ui)
        sleep.checkDiscard(false)
        nativeScheduleChecks(prefs,view,origin,results,ui)
        nativeMonitorChecks(view,origin,ui)
        val windowSeed = prefs.nativeWebsiteSettings()
        windowSeed.getJSONObject("content").put("enableForceDark",false).put("forceDarkPerHost",org.json.JSONObject())
            .put("forceDarkOptions",org.json.JSONObject(AppearancePolicy.defaults))
        ui { check(view.applyPageStyle(websiteStyle(windowSeed),true)) }
        ui { view.navigate("$origin/scroll-bars") }
        val end = android.os.SystemClock.elapsedRealtime() + 10000
        while (results.poll(250,java.util.concurrent.TimeUnit.MILLISECONDS) != "/scroll-bars")
            check(android.os.SystemClock.elapsedRealtime() < end) { "Missing scrollbar page" }
        for (pinned in listOf(false,true,false)) {
            windowSeed.getJSONObject("appearance").put("alwaysShowScrollbars",pinned)
            ui { check(view.applyPageStyle(websiteStyle(windowSeed),true)) }
            Thread.sleep(1500)
            val shot = requireNotNull(uiAutomation.takeScreenshot())
            try {
                val marks = (shot.height / 12 until shot.height / 6).count { y ->
                    (shot.width * 97 / 100 until shot.width).any { x -> android.graphics.Color.red(shot.getPixel(x,y)) < 200 }
                }
                check(if (pinned) marks > shot.height / 24 else marks == 0) { "Native scrollbar pinned=$pinned rows=$marks" }
                app.cacheDir.resolve("bars-native-$pinned.png").outputStream().use {
                    shot.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
                }
            } finally { shot.recycle() }
        }
        nativeWindowChecks(view,origin,windows,ui)
        verify(1,STOP,"ask","NotAllowedError/NotAllowedError")
        verify(2,STOP,PLAY,"yes/yes")
        verify(3,PLAY,QUIET,"yes/NotAllowedError")
        verify(4,PLAY,STOP,"NotAllowedError/NotAllowedError")
        Thread.sleep(750)
        events.clear()
        verify(5,PLAY,"ask","yes/yes")
        check(events.poll(4,SECONDS) == true) { "No mixed audio reached Android" }
        Thread.sleep(550)
        output.muted = true
        check(events.poll(2,SECONDS) == false) { "Mute did not suspend output" }
        Thread.sleep(150)
        val first = output.playedFrames
        check(first > 1000) { "Playback head stopped at $first" }
        output.muted = false
        check(events.poll(3,SECONDS) == true) { "No audio after unmuting" }
        Thread.sleep(450)
        output.foreground = false
        check(events.poll(2,SECONDS) == false)
        Thread.sleep(150)
        check(output.playedFrames > first + 1000) { "Playback head did not resume" }
        output.stop()
        Thread.sleep(500)
        check(output.released)
        privateStorageChecks(activity,view,origin,home.resolve("issuers.pem").readText(),results,ui)
        android.util.Log.i("GribbleCheck","AudioTrack played ${output.playedFrames} frames")
    } finally {
        output.stop()
        server.close()
        ui { view.stop(); activity.finish() }
        hub?.let { if (!it.waitFor(2,SECONDS)) it.destroyForcibly() }
        NativePageActivity.removeSession(home)
    }
}
