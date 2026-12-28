package org.gribble.browser

import android.app.Application
import androidx.webkit.WebViewCompat
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.*

internal fun tabAudioChecks(app: Application, ui: (() -> Unit) -> Unit) {
    for (playing in listOf(true,false)) for (manual in listOf(true,false)) {
        check(!suppressBackground("play-all",playing,manual))
        check(suppressBackground("only-active",playing,manual))
        check(suppressBackground("prioritize-active",playing,manual) == (playing && !manual))
    }
    lateinit var engine: GribbleEngineBox
    lateinit var prefs: UserSettings
    fun muted(id: Int) = WebViewCompat.isAudioMuted(requireNotNull(engine.webViewForTab(id)))
    fun awaitMuted(expected: Boolean) {
        repeat(80) {
            var match=false
            ui { match=muted(1)==expected }
            if (match) return
            Thread.sleep(125)
        }
        error("Background mute never reached $expected")
    }
    fun awaitSpeaker(expected: Boolean) {
        repeat(60) {
            var match=false
            ui { match=engine.audio.audible(2)==expected }
            if (match) return
            Thread.sleep(100)
        }
        error("Speaker for tab 2 never reached $expected")
    }
    ui {
        engine=GribbleEngineBox()
        prefs=UserSettings(app)
        prefs.autoplayPolicy=PLAY
        prefs.tabAudioPolicy="only-active"
        engine.bindSettings(prefs)
    }
    try {
        ui {
            check(engine.audio.supported) { "Test device requires MUTE_AUDIO" }
            check(UserSettings(app).tabAudioPolicy=="only-active")
            engine.newTab()
            engine.newTab()
            check(!muted(1) && muted(2))
            engine.selectTab(2)
            check(muted(1) && !muted(2))
            engine.audio.setMuted(2, !engine.audio.muted(2))
            prefs.tabAudioPolicy="play-all"
            engine.audio.refresh()
            check(!muted(1) && muted(2))
            engine.audio.setMuted(2, !engine.audio.muted(2))
            engine.setJavaScriptEnabled(true)
            prefs.tabAudioPolicy="prioritize-active"
            engine.audio.refresh()
            check(!muted(1) && !muted(2))
            // A looping WAV with silent samples exercises the media element
            // without producing sound. No network or device volume changes.
            engine.loadHtml("""<audio loop></audio><script>
                const data = new Uint8Array(8044), v = new DataView(data.buffer);
                const tag = (i,s) => Array.from(s).forEach((c,n)=>data[i+n]=c.charCodeAt(0));
                tag(0,'RIFF'); v.setUint32(4,8036,true); tag(8,'WAVEfmt ');
                v.setUint32(16,16,true); v.setUint16(20,1,true); v.setUint16(22,1,true);
                v.setUint32(24,8000,true); v.setUint32(28,8000,true);
                v.setUint16(32,1,true); v.setUint16(34,8,true); tag(36,'data');
                v.setUint32(40,8000,true); data.fill(128,44);
                const track = document.querySelector('audio');
                track.autoplay=true;
                track.src=URL.createObjectURL(new Blob([data],{type:'audio/wav'}));
            </script>""",2,"https://audio.invalid/")
        }
        awaitMuted(true)
        ui {
            engine.newTab(deferred=true)
            engine.audio.setMuted(3, !engine.audio.muted(3))
            engine.wake(3)
            check(muted(1) && muted(3))
            engine.closeTab(3)
            check(muted(1))
            engine.audio.setMuted(2, !engine.audio.muted(2))
            check(!muted(1) && muted(2))
            engine.audio.setMuted(2, !engine.audio.muted(2))
        }
        awaitMuted(true)
        ui {
            check(engine.audio.audible(2))
            engine.selectTab(1)
            check(engine.audio.audible(2) && !engine.audio.audible(1))
            engine.audio.setMuted(2, !engine.audio.muted(2))
            check(!engine.audio.audible(2))
            engine.audio.setMuted(2, !engine.audio.muted(2))
            check(engine.audio.audible(2))
            engine.webViewForTab(2)!!.evaluateJavascript("track.pause()",null)
        }
        awaitSpeaker(false)
        ui { engine.webViewForTab(2)!!.evaluateJavascript("track.play()",null) }
        awaitSpeaker(true)
        ui {
            engine.selectTab(2)
            engine.webViewForTab(2)!!.evaluateJavascript("track.pause()",null)
        }
        awaitMuted(false)
        ui {
            prefs.tabAudioPolicy = "play-all"
            engine.selectTab(1)
            engine.webViewForTab(2)!!.evaluateJavascript("track.play()",null)
        }
        awaitSpeaker(true)
        ui {
            check(engine.discard(2))
            check(!engine.audio.audible(2))
            engine.audio.setMuted(2, !engine.audio.muted(2))
            engine.closeTab(2)
            check(!engine.audio.muted(2) && !muted(1))
            if (org.gribble.browser.BuildConfig.HAS_RENDERER) {
                check(engine.createNativeTab())
                val tab = engine.nativeTabs.values.single()
                prefs.tabAudioPolicy = "only-active"
                engine.audio.refresh()
                check(tab.muted && !muted(1))
                engine.selectTab(tab.id)
                check(!tab.muted && muted(1))
                prefs.tabAudioPolicy = "prioritize-active"
                engine.audio.refresh()
                check(!muted(1))
                tab.reportAudio(true)
                check(muted(1))
                engine.audio.setMuted(tab.id, !engine.audio.muted(tab.id))
                check(tab.muted && !muted(1))
                engine.selectTab(1)
                check(tab.muted)
                engine.audio.setMuted(tab.id, !engine.audio.muted(tab.id))
                check(!tab.muted && engine.audio.audible(tab.id))
                engine.selectTab(tab.id)
                check(muted(1))
                prefs.tabAudioPolicy = "play-all"
                engine.audio.refresh()
                check(!muted(1) && !tab.muted)
                prefs.tabAudioPolicy = "prioritize-active"
                engine.audio.refresh()
                check(muted(1))
                engine.closeTab(tab.id)
                check(!engine.audio.audible(tab.id))
                check(!muted(1))
            }
        }
    } finally {
        ui { engine.close() }
    }
}
