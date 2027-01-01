package org.gribble.browser

import android.content.Context
import android.os.SystemClock
import android.util.Base64
import java.io.File
import org.gribble.browser.downloads.TorrentBridge
import org.json.JSONObject

/** Exercises both JNI libraries. No swarm joins or file transfers. */
internal fun downloadBridgeChecks(context: Context) {
    val schedule = TorrentBridge.plan(JSONObject("""{
        "operation":"schedule","globalLimit":2,"perHostLimit":1,"jobs":[
            {"id":"running","host":"a.test","state":"running"},
            {"id":"waiting","host":"a.test","state":"queued"},
            {"id":"ready","host":"b.test","state":"queued"}]
    }"""))
    check(schedule.getJSONArray("readyIds").toString() == """["ready"]""")
    val mixed = TorrentBridge.plan(JSONObject("""{
        "operation":"schedule","globalLimit":3,"torrentLimit":1,"jobs":[
            {"id":"system:1","kind":"system","state":"running"},
            {"id":"finished","kind":"torrent","state":"seeding"},
            {"id":"one","kind":"torrent","state":"queued"},
            {"id":"two","kind":"torrent","state":"queued"},
            {"id":"web","host":"b.test","state":"queued"}]
    }"""))
    check(mixed.getJSONArray("readyIds").toString() == """["one","web"]""")
    val rename = TorrentBridge.plan(JSONObject("""{
        "operation":"rename","mask":"*name*.*ext*",
        "candidates":[{"url":"https://www.example.co.uk/a.txt","filename":"🪐.txt"}]
    }"""))
    check(rename.getJSONArray("files").getJSONObject(0).getString("relativePath") == "🪐.txt")
    check(TorrentBridge.retryDelayMs(1_000, 3) == 8_000)
    check(TorrentBridge.retryDelayMs(60_000, 10) == 60_000)

    // BEP 52 file tree with one five-byte file containing "hello", no v1 metadata.
    val metadata = Base64.decode(
        "ZDQ6aW5mb2Q5OmZpbGUgdHJlZWQ4OvCfqpAudHh0ZDA6ZDY6bGVuZ3RoaTVlMTE6cGllY2VzIHJvb3QzMjos8k26X7CjDiboOyrFueKeGxYeXB+nQl5zBDNik4uYJGVlZTEyOm1ldGEgdmVyc2lvbmkyZTQ6bmFtZTg68J+qkC50eHQxMjpwaWVjZSBsZW5ndGhpMTYzODRlZWU=",
        Base64.DEFAULT
    )
    val file = File.createTempFile("🪐-test", ".torrent", context.cacheDir)
    try {
        file.writeBytes(metadata)
        check(TorrentBridge.available)
        val bridge = TorrentBridge(context)
        fun command(op: String) = JSONObject().put("op", op).put("id", "offline")
        bridge.use {
            val preview = bridge.request(command("preview").put("source", file.absolutePath))
            check(!preview.has("error")) { preview.toString() }
            val deadline = SystemClock.elapsedRealtime() + 5_000
            var status: JSONObject
            do {
                status = bridge.request(command("status").put("details", true))
                if (status.optString("state") != "resolving") break
                Thread.sleep(20)
            } while (SystemClock.elapsedRealtime() < deadline)
            check(status.optString("state") == "ready") { status.toString() }
            check(status.getString("v2") == "6e10992ee5d00aea7fd6f9f3550e2ebe387e8927ec8131658df1c74f40e95329")
            val entry = status.getJSONArray("files").getJSONObject(0)
            check(entry.getString("path") == "🪐.txt" && entry.getLong("size") == 5L)
            check(!bridge.request(command("remove")).has("error"))
        }
        check(bridge.request(command("status")).has("error"))
    } finally {
        file.delete()
    }
}

// Isolated debug application with GRIBBLE_TORRENT_LOOPBACK and the independent
// Tests/LibTorrent/Loopback.py peer on ports 38161 (tracker) and 38162 (seed).
internal fun downloadLoopbackChecks(context: Context) {
    check(context.packageName == "org.gribble.browser.downloadcheck")
    val root = java.nio.file.Files.createTempDirectory(context.cacheDir.toPath(), "swarm").toFile()
    val hash = "8bdefa4c5f661ca8ee1f12949ee33aef8bbef42ada89f6b2d81ed20ddc130b02"
    val source = "magnet:?xt=urn:btmh:1220$hash&tr=http%3A%2F%2F127.0.0.1%3A38161%2Fannounce"
    val prefs = JSONObject().put("torrentDHT", false).put("torrentPEX", false)
        .put("torrentLSD", false).put("torrentIPv4Only", true)
    try {
        TorrentBridge(context).use { bridge ->
            fun command(op: String) = JSONObject().put("op", op).put("id", "loopback")
            fun await(state: String): JSONObject {
                val deadline = SystemClock.elapsedRealtime() + 20000
                while (true) {
                    val result = bridge.request(command("status").put("details", true))
                    if (result.optString("state") == state) return result
                    check(!result.has("error") && SystemClock.elapsedRealtime() < deadline) { result.toString() }
                    Thread.sleep(50)
                }
            }
            val preview = bridge.request(command("preview").put("source", source).put("preferences", prefs))
            check(!preview.has("error")) { preview.toString() }
            val meta = await("ready")
            check(meta.getString("v2") == hash && !meta.has("v1") && root.listFiles()?.isEmpty() == true)
            val start = bridge.request(command("start").put("directory", root.absolutePath)
                .put("files", org.json.JSONArray().put(0)).put("preferences", prefs))
            check(!start.has("error")) { start.toString() }
            val done = await("complete")
            check(done.getLong("downloadedSize") == 261906L && done.getLong("uploadedSize") == 0L)
            val bytes = File(root, "example.bin").readBytes()
            val digest = java.security.MessageDigest.getInstance("SHA-256").digest(bytes)
            check(digest.joinToString("") { "%02x".format(it) } ==
                "c55f30dceba66af5e064d45a139ec283803107413a284db725e815efe9a43754")
        }
    } finally {
        root.deleteRecursively()
    }
}
