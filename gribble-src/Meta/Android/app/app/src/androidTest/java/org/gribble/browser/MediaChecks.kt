package org.gribble.browser

import android.app.Instrumentation
import android.util.Base64
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel

internal fun Instrumentation.mediaChecks(model: BrowserModel,ui: (() -> Unit) -> Unit) {
    val video=context.assets.open("red-with-second-in-gray-64x36.webm").use { Base64.encodeToString(it.readBytes(),Base64.NO_WRAP) }
    val origin="https://media.invalid"
    val prefs=model.settings
    ui {
        check(siteOrigin(" MEDIA.invalid:443/a?b=c#d ")==origin)
        check(siteOrigin("media.invalid:8443")=="$origin:8443")
        for (input in listOf("","http://media.invalid","file:///test","https://user@media.invalid","media.invalid:99999","media.invalid:0","*.invalid"))
            check(siteOrigin(input)==null) { input }
        prefs.siteDecisions="{}"
        prefs.blockedSensors=""
        prefs.saveSite(origin,mapOf("Camera" to "allow","Location" to "block",MEDIA to STOP))
        val saved=UserSettings(targetContext)
        check(saved.policy(origin,setOf(Sensor.Camera),false)=="allow")
        check(saved.policy(origin,setOf(Sensor.Camera),true)=="ask")
        check(saved.policy(origin,setOf(Sensor.Location),true)=="block")
        check(saved.policy("$origin:8443",setOf(Sensor.Location),false)=="ask")
        prefs.setDecision(origin,setOf(Sensor.Camera),"ask")
        check(prefs.mediaPolicy(origin)==STOP)
        prefs.saveSite(origin,mapOf("Location" to "ask",MEDIA to "ask"))
        check(prefs.decisions().length()==0)
        model.newTab("",false)
        model.updateJavaScript(true)
    }
    fun verify(global: String, rule: String?, expected: String, target: String = origin) {
        val token=System.nanoTime().toString()
        val html="""<!doctype html><video muted playsinline src="data:video/webm;base64,$video"></video>
            <script>
            const audio=new Audio();
            const wave=new Uint8Array(8044), header=new DataView(wave.buffer);
            wave.set([82,73,70,70,0,0,0,0,87,65,86,69,102,109,116,32,16,0,0,0,1,0,1,0]);
            header.setUint32(4,8036,true);header.setUint32(24,8000,true);header.setUint32(28,8000,true);
            wave.set([1,0,8,0,100,97,116,97],32);header.setUint32(40,8000,true);wave.fill(128,44);
            audio.src='data:audio/wav;base64,'+btoa(String.fromCharCode(...wave));
            const attempt=m=>m.play().then(()=>{m.pause();return 'yes'},e=>e.name);
            Promise.all([attempt(document.querySelector('video')),attempt(audio)]).then(r=>document.title='$token'+r.join('/'));
            </script>"""
        ui {
            prefs.autoplayPolicy=global
            prefs.saveSite(origin,mapOf(MEDIA to (rule ?: "ask")))
            model.engine.updateViews()
            check(model.engine.loadHtml(html,model.activeTabId,"$target/$token"))
        }
        var result=""
        repeat(170) {
            Thread.sleep(100)
            ui { result=model.engine.webViewForTab(model.activeTabId)?.title.orEmpty() }
            if (result.startsWith(token)) {
                check(result=="$token$expected") { "$global / $rule produced ${result.removePrefix(token)}" }
                return
            }
        }
        error("Media fixture timed out for $global / $rule: ${result.take(60)}")
    }
    verify(PLAY,null,"yes/yes")
    verify(QUIET,null,"yes/NotAllowedError")
    verify(STOP,null,"NotAllowedError/NotAllowedError")
    verify(STOP,PLAY,"yes/yes")
    verify(STOP,PLAY,"NotAllowedError/NotAllowedError","$origin:8443")
    verify(STOP,PLAY,"yes/yes")
    verify(PLAY,STOP,"NotAllowedError/NotAllowedError")
    verify(PLAY,STOP,"yes/yes","https://other.invalid")
    verify(PLAY,STOP,"NotAllowedError/NotAllowedError")
    verify(PLAY,null,"yes/yes")
}
