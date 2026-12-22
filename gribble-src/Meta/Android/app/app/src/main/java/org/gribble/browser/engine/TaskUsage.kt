package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.os.Process
import android.os.SystemClock
import android.system.Os
import android.system.OsConstants
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import org.gribble.renderercheck.LiveSurface
import org.json.JSONArray
import java.io.File
import kotlin.math.roundToInt

internal data class TaskUsage(val pid: Int, val name: String, val residentMiB: Long?, val cpu: Int?)
internal data class TaskReport(val processes: List<TaskUsage>, val unavailable: Boolean)

internal class TaskSampler {
    private val pageBytes = Os.sysconf(OsConstants._SC_PAGESIZE)
    private val frequency = Os.sysconf(OsConstants._SC_CLK_TCK)
    private var previous = emptyMap<Int, Reading>()

    internal data class Reading(val start: Long, val cpu: Long, val pages: Long, val time: Long) {
        fun percent(old: Reading?, hz: Long): Int? {
            if (old == null || old.start != start || time <= old.time || cpu < old.cpu || hz <= 0) return null
            return (100_000.0 * (cpu-old.cpu) / hz / (time-old.time)).roundToInt()
        }
    }

    // /proc/<pid>/stat fields 14, 15, 22 and 24. The process name may contain spaces and ')'.
    internal fun parse(stat: String, time: Long): Reading {
        val fields = stat.substringAfterLast(") ").split(' ')
        return Reading(fields[19].toLong(),fields[11].toLong()+fields[12].toLong(),fields[21].toLong(),time)
    }

    private fun read(pid: Int): Reading? = runCatching {
        val stat = File("/proc/$pid/stat")
        if (Os.stat(stat.path).st_uid != Process.myUid()) return null
        parse(stat.readText(),SystemClock.elapsedRealtime())
    }.getOrNull()

    private suspend fun inventory(surface: LiveSurface): JSONArray? {
        val reply = CompletableDeferred<JSONArray>()
        if (!surface.requestProcesses { reply.complete(it) }) return null
        return withTimeoutOrNull(1500) { reply.await() }
    }

    suspend fun sample(surface: LiveSurface?): TaskReport = sampleAll(listOfNotNull(surface))

    suspend fun sampleAll(surfaces: List<LiveSurface>): TaskReport {
        val replies = coroutineScope { surfaces.map { async { inventory(it) } }.awaitAll() }
        return withContext(Dispatchers.IO) {
            val names = linkedMapOf(Process.myPid() to uiText("Android browser"))
            for (rows in replies.filterNotNull()) for (i in 0 until rows.length()) {
                val row = rows.optJSONArray(i) ?: continue
                val pid = row.optInt(0)
                if (pid <= 0 || pid in names) continue
                names[pid] = when (row.optString(1).removePrefix("ladybird-")) {
                    "ladybird","hub" -> uiText("Gribble Hub")
                    "render" -> uiText("Web content")
                    "net" -> uiText("Network")
                    "gpu" -> uiText("Compositor")
                    "image" -> uiText("Image decoder")
                    "usercss" -> uiText("User CSS")
                    "audio" -> uiText("Audio")
                    "media" -> uiText("Media")
                    "video" -> uiText("Video decoder")
                    "camera" -> uiText("Camera")
                    "webrtc" -> uiText("WebRTC")
                    else -> uiText("Gribble helper")
                }
            }
            val readings = mutableMapOf<Int, Reading>()
            val tasks = names.map { (pid,name) ->
                val now = read(pid)
                if (now != null) readings[pid] = now
                val memory = now?.pages?.takeIf { it >= 0 && pageBytes > 0 }?.let { it*pageBytes/1048576 }
                TaskUsage(pid,name,memory,now?.percent(previous[pid],frequency))
            }
            previous = readings
            TaskReport(tasks,null in replies)
        }
    }
}
