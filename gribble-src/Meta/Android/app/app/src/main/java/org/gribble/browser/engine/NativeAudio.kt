package org.gribble.browser.engine

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.system.Os
import android.system.OsConstants
import android.system.StructPollfd
import java.io.File
import java.io.FileDescriptor
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.concurrent.thread
import kotlin.math.abs

/** A single website session. Only AudioServer writes the private FIFO. */
internal class NativeAudio(context: Context, private val activity: (Boolean) -> Unit) {
    private val manager = context.applicationContext.getSystemService(AudioManager::class.java)
    private val main = Handler(Looper.getMainLooper())
    private val attributes = AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
        .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build()
    @Volatile private var stopped = false
    @Volatile var muted = false
    @Volatile var foreground = false
    @Volatile private var focus = 0
    @Volatile private var request: AudioFocusRequest? = null
    @Volatile var playedFrames = 0L
        private set
    @Volatile var released = false
        private set
    private var track: AudioTrack? = null
    private var active = false
    @Volatile private var lastSound = 0L
    val hasPlayback: Boolean
        get() = lastSound > 0 && SystemClock.elapsedRealtime() - lastSound <= 600
    private var retryAt = 0L

    fun prepare(home: File) {
        val path = home.resolve("audio.fifo").absolutePath
        Os.mkfifo(path,OsConstants.S_IRUSR or OsConstants.S_IWUSR)
        // Keep a write descriptor locally so an idle reader survives service restarts.
        val fd = Os.open(path,OsConstants.O_RDWR or OsConstants.O_CLOEXEC or OsConstants.O_NONBLOCK,0)
        thread(name="Gribble audio",isDaemon=true) {
            try {
                stream(fd)
            } catch (error: Exception) {
                if (!stopped) android.util.Log.w("NativeAudio","Audio output unavailable",error)
            } finally {
                releaseOutput()
                Os.close(fd)
                released = true
            }
        }
    }

    fun stop() { stopped = true }

    private fun acquire(now: Long): Boolean {
        if (request != null) return focus == AudioManager.AUDIOFOCUS_GAIN
        if (now < retryAt) return false
        lateinit var next: AudioFocusRequest
        next = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(attributes)
            .setOnAudioFocusChangeListener({ value -> if (request === next) focus = value },main)
            .build()
        request = next
        focus = AudioManager.AUDIOFOCUS_GAIN
        if (manager.requestAudioFocus(next) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return true
        request = null
        focus = 0
        retryAt = now + 1500
        return false
    }

    private fun playing(value: Boolean) {
        if (active == value) return
        active = value
        main.post { if (!stopped) activity(value) }
    }

    private fun releaseOutput() {
        playing(false)
        track?.let {
            try {
                playedFrames += it.playbackHeadPosition.toLong() and 0xffffffffL
                it.pause()
                it.flush()
            } finally {
                it.release()
            }
        }
        track = null
        val previous = request
        request = null
        if (previous != null) manager.abandonAudioFocusRequest(previous)
        focus = 0
    }

    private fun output(): AudioTrack {
        track?.let { return it }
        val channels = AudioFormat.CHANNEL_OUT_STEREO
        val encoding = AudioFormat.ENCODING_PCM_FLOAT
        val size = AudioTrack.getMinBufferSize(44100,channels,encoding)
        require(size > 0)
        val format = AudioFormat.Builder().setSampleRate(44100).setChannelMask(channels).setEncoding(encoding).build()
        val next = AudioTrack.Builder().setAudioAttributes(attributes).setAudioFormat(format)
            .setBufferSizeInBytes(maxOf(size,1764*8)).setTransferMode(AudioTrack.MODE_STREAM).build()
        track = next
        next.play()
        return next
    }

    private fun stream(fd: FileDescriptor) {
        val poll = arrayOf(StructPollfd().also { it.fd=fd; it.events=OsConstants.POLLIN.toShort() })
        val bytes = ByteBuffer.allocateDirect(8192).order(ByteOrder.nativeOrder())
        val samples = bytes.asFloatBuffer()
        while (!stopped) {
            val available = Os.poll(poll,if (track == null) 250 else 30)
            val now = SystemClock.elapsedRealtime()
            if (stopped) break
            val count = if (available > 0) {
                bytes.clear()
                Os.read(fd,bytes)
            } else 0
            if (muted || !foreground || now-lastSound > 600) {
                if (track != null || request != null) releaseOutput()
            }
            if (count <= 0) continue
            var signal = false
            for (i in 0 until count/4) {
                val sample = samples.get(i)
                if (!sample.isFinite()) samples.put(i,0f)
                else if (abs(sample) > 0.0001f) signal = true
            }
            // Discard needs the input signal even when the output device is muted or released.
            if (signal) lastSound = now
            if (muted || !foreground) continue
            if (!signal && track == null) continue
            if (!acquire(now)) {
                playing(false)
                track?.takeIf { it.playState == AudioTrack.PLAYSTATE_PLAYING }?.let {
                    it.pause()
                    it.flush()
                }
                continue
            }
            try {
                val device = output()
                if (device.playState != AudioTrack.PLAYSTATE_PLAYING) device.play()
                bytes.flip()
                val written = device.write(bytes,count,AudioTrack.WRITE_BLOCKING)
                if (written < 0) releaseOutput()
                else playing(now-lastSound < 350)
            } catch (error: IllegalStateException) {
                android.util.Log.w("NativeAudio","Playback device disconnected",error)
                releaseOutput()
                retryAt = now + 1500
            }
        }
    }
}
