package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.os.Handler
import android.os.Looper
import android.webkit.WebView
import androidx.compose.runtime.mutableStateMapOf
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature

internal val audioPolicies = linkedMapOf(
    "play-all" to uiText("Play all tabs"),
    "only-active" to uiText("Play only the active tab"),
    "prioritize-active" to uiText("Prioritize the active tab while playing")
)

// LibWebView/Settings.h, TabSettings::suppresses_background_audio.
internal fun suppressBackground(policy: String, playing: Boolean, manuallyMuted: Boolean) =
    policy == "only-active" || (policy == "prioritize-active" && playing && !manuallyMuted)

internal class TabAudio(
    private val views: Map<Int, WebView>,
    private val selected: () -> Int,
    private val policy: () -> String,
    private val native: () -> Map<Int,NativeTab>
) {
    val supported by lazy { WebViewFeature.isFeatureSupported(WebViewFeature.MUTE_AUDIO) }
    private val manual = mutableStateMapOf<Int,Boolean>()
    private val handler = Handler(Looper.getMainLooper())
    private val playing = mutableSetOf<Int>()
    private val speakers = mutableStateMapOf<Int, Boolean>()
    private val probes = mutableMapOf<Int, Probe>()

    fun audible(id: Int) = speakers[id] == true
    fun hasPlayback(id: Int) = id in playing

    // A page can request a recheck, never declare itself audible. Coalesce
    // media events and periodically recheck only tabs with ongoing playback.
    private inner class Probe(val id: Int, val view: WebView) : Runnable {
        private var queued = false
        private var dirty = false
        fun schedule(delay: Long = 0) {
            if (!view.settings.javaScriptEnabled) return
            if (queued) {
                if (delay == 0L) dirty = true
                return
            }
            queued = true
            handler.postDelayed(this, delay)
        }
        override fun run() {
            if (probes[id] !== this || views[id] !== view) return
            if (!view.settings.javaScriptEnabled) { queued = false; return }
            dirty = false
            view.evaluateJavascript(PLAYING) { result ->
                if (probes[id] !== this || views[id] !== view) return@evaluateJavascript
                queued = false
                val next = result == "true" && view.settings.javaScriptEnabled
                val changed = if (next) playing.add(id) else playing.remove(id)
                if (changed) applyMute()
                if (dirty || next || (id == selected() && !hasEvents)) schedule(500)
            }
        }
    }

    private val hasEvents by lazy { WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT) }

    fun install(view: WebView) {
        if (hasEvents) WebViewCompat.addDocumentStartJavaScript(view, """
            (() => {
                const wake = console.debug.bind(console, '$MEDIA_EVENT');
                for (const name of ['playing','pause','ended','volumechange','canplay','emptied','waiting'])
                    document.addEventListener(name, wakeMedia, true);
                function wakeMedia(event) {
                    if (event.isTrusted && event.target instanceof HTMLMediaElement) wake();
                }
                window.addEventListener('pageshow', () => wake());
            })();
        """.trimIndent(),setOf("*"))
    }

    fun checkPlayback(id: Int) {
        val view = views[id] ?: return
        probes.getOrPut(id) { Probe(id,view) }.schedule()
    }

    fun receive(id: Int, message: String): Boolean {
        if (message != MEDIA_EVENT) return false
        checkPlayback(id)
        return true
    }

    fun resetPlayback(id: Int) {
        probes.remove(id)?.let { handler.removeCallbacks(it) }
        speakers.remove(id)
        if (playing.remove(id)) applyMute()
    }

    fun muted(id: Int) = manual[id] == true

    fun setMuted(id: Int, value: Boolean) {
        if (value) manual[id] = true else manual.remove(id)
        refresh()
    }

    fun forget(id: Int) {
        resetPlayback(id)
        manual.remove(id)
    }

    fun stop() {
        probes.values.forEach { handler.removeCallbacks(it) }
        probes.clear()
        playing.clear()
        speakers.clear()
    }

    fun refresh() {
        checkPlayback(selected())
        applyMute()
    }

    private fun setSpeaker(id: Int, audible: Boolean) {
        if (audible) speakers[id] = true else speakers.remove(id)
    }

    private fun applyMute() {
        val active = selected()
        val pages = native()
        val activePlaying = pages[active]?.audible ?: (active in playing)
        val suppress = suppressBackground(policy(),activePlaying,muted(active))
        for (tab in pages.values) {
            val mute = muted(tab.id) || (tab.id != active && suppress)
            if (tab.muted != mute) tab.muted = mute
            setSpeaker(tab.id, tab.audible && !mute)
        }
        for ((id, view) in views) {
            val mute = supported && (muted(id) || (id != active && suppress))
            if (supported && WebViewCompat.isAudioMuted(view) != mute) WebViewCompat.setAudioMuted(view,mute)
            setSpeaker(id, id in playing && !mute)
        }
    }

    private companion object {
        const val MEDIA_EVENT = "gribble:media-change"
        const val PLAYING = """(function playing(doc) {
            if (!doc) return false;
            for (const m of doc.querySelectorAll('audio,video')) {
                if (!m.paused && !m.ended && !m.muted && m.volume > 0 && m.readyState >= 3 &&
                    (m.tagName === 'AUDIO' || m.webkitAudioDecodedByteCount !== 0)) return true;
            }
            for (const f of doc.querySelectorAll('iframe,frame')) {
                if (playing(f.contentDocument)) return true;
            }
            return false;
        })(document)"""
    }
}
