package org.gribble.browser.downloads

import android.content.Context
import android.net.Uri
import java.io.File
import java.util.UUID
import kotlinx.coroutines.*
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONArray
import org.json.JSONObject

private const val MAX_METADATA = 16 * 1024 * 1024
private const val MAX_PREVIEWS = 4

private fun JSONObject.identities(): Map<String, String> = buildMap {
    for (key in listOf("v1", "v2")) {
        val hash = optString(key).lowercase()
        if (hash.isEmpty()) continue
        require(hash.length == (if (key == "v1") 40 else 64) && hash.all { it in "0123456789abcdef" })
        put(key, hash)
    }
    require(isNotEmpty())
}

// Pad files can leave holes in the native indices. Selection is by the
// original file index, never the displayed position in the list.
private fun JSONObject.manifest(): Map<Int, Pair<String, Long>> {
    val entries = getJSONArray("files")
    require(entries.length() in 1..100000)
    return buildMap {
        for (i in 0 until entries.length()) {
            val entry = entries.getJSONObject(i)
            val index = entry.getInt("index")
            val path = entry.getString("path")
            val size = entry.getLong("size")
            require(index >= 0 && size >= 0 && path.isNotEmpty())
            require(put(index, path to size) == null)
        }
    }
}

/** Engine IDs never come from filenames, magnets, URLs or page scripts. */
internal class TorrentTransfers(private val context: Context, private val root: File, private val privateSession: Boolean) {
    private val engine = lazy { TorrentBridge(context) }
    private val lock = Mutex()
    private val previews = mutableMapOf<String, String>()
    private var closed = false

    private fun prefs() = DownloadSettings.read(context, privateSession)
    private fun data(id: String) = File(root, id)
    private fun command(op: String, id: String) = JSONObject().put("op",op).put("id",id)

    private suspend fun request(input: JSONObject) = withContext(Dispatchers.IO) {
        lock.withLock {
            check(!closed)
            engine.value.request(input).also {
                if (it.has("error") && it.optString("error").isNotEmpty()) throw TransferFailure("Torrent request failed")
            }
        }
    }

    suspend fun preview(source: String): String {
        check(TorrentBridge.available && prefs().getBoolean("torrentEnabled")) { "Torrents are disabled" }
        require(source.length in 1..65536 && previews.size < MAX_PREVIEWS)
        val id = UUID.randomUUID().toString()
        val uri = Uri.parse(source)
        require(uri.scheme == "content" || source.startsWith("magnet:?", true))
        previews[id] = ""
        try {
            val local = if (uri.scheme == "content") withContext(Dispatchers.IO) {
                val target = File(data(id), "metadata.torrent")
                check(target.parentFile!!.mkdirs())
                checkNotNull(context.contentResolver.openInputStream(uri)).use { input ->
                    target.outputStream().use { out ->
                        val bytes = ByteArray(64 * 1024)
                        var size = 0
                        while (true) {
                            ensureActive()
                            val read = input.read(bytes)
                            if (read < 0) break
                            size += read
                            require(size <= MAX_METADATA) { "Torrent file too large" }
                            out.write(bytes, 0, read)
                        }
                    }
                }
                target.absolutePath
            } else "magnet:" + source.substringAfter(':')
            request(command("preview",id).put("source",local).put("preferences", prefs()))
            check(previews.containsKey(id))
            previews[id] = local
            return id
        } catch (error: Throwable) {
            withContext(NonCancellable) { discard(id) }
            throw error
        }
    }

    private suspend fun inspect(id: String, details: Boolean = false) = request(command("status", id).put("details", details))

    fun isMagnet(id: String) = previews[id]?.startsWith("magnet:") == true

    suspend fun status(id: String): JSONObject {
        require(previews.containsKey(id))
        return inspect(id,true)
    }

    suspend fun discard(id: String) {
        if (previews.remove(id) == null) return
        remove(id)
        withContext(Dispatchers.IO) { data(id).deleteRecursively() }
    }

    private suspend fun remove(id: String) {
        runCatching { request(command("remove", id)) }
    }

    suspend fun accept(id: String, files: List<Int>, directory: String, current: Collection<Transfer>, paused: Boolean): Transfer {
        val status = status(id)
        require(status.getString("state") == "ready")
        val manifest = withContext(Dispatchers.Default) { status.manifest() }
        require(files.isNotEmpty() && files.toSet().size == files.size)
        val total = files.fold(0L) { sum, index ->
            Math.addExact(sum,manifest.getValue(index).second)
        }
        require(root.usableSpace >= total) { "Not enough space for torrent staging" }
        val hashes = status.identities()
        require(current.none { item ->
            item.row.kind == "torrent" && item.row.state != "canceled" &&
                hashes.any { (key, value) -> item.row.details.optString(key).equals(value,true) }
        }) { "This torrent is already in Downloads" }
        val name = status.getString("name")
        val row = DownloadRow(id, name, if (paused) "paused" else "queued", "torrent",
            protocol = status.optString("protocol"), destination = directory, total = total, details = status)
        val source = checkNotNull(previews.remove(id))
        // An accepted preview must not consume peers or keep resolving while
        // waiting in the queue. Revalidate its identity before starting.
        withContext(NonCancellable) { remove(id) }
        return Transfer(row, source, directory, files)
    }

    suspend fun run(item: Transfer, continueSeeding: (Int) -> Boolean, update: () -> Unit) {
        val id = item.id
        require(item.source == File(data(id), "metadata.torrent").absolutePath || parseMagnet(item.source) != null)
        val payload = File(data(id), "payload")
        val resume = payload.isDirectory
        require(resume || payload.mkdirs())
        val options = prefs()
        require(options.getBoolean("torrentEnabled"))
        val destination = DownloadDestination(context, item.directory, privateSession)
        withContext(Dispatchers.IO) { destination.checkAccess() }
        try {
            request(command("preview", id).put("source",item.source).put("preferences",options))
            var metadata = inspect(id,true)
            while (metadata.optString("state") == "resolving") {
                delay(500)
                metadata = inspect(id,true)
            }
            require(metadata.optString("state") == "ready")
            val accepted = item.row
            require(metadata.identities() == accepted.details.identities() &&
                metadata.getString("name") == accepted.name &&
                metadata.getString("protocol") == accepted.protocol &&
                withContext(Dispatchers.Default) { metadata.manifest() == accepted.details.manifest() }
            ) { "Torrent metadata changed" }
            item.row = item.row.copy(details = metadata)
            request(command("start", id).put("directory",payload.absolutePath).put("files",JSONArray(item.selected))
                .put("preferences",options).put("resume",resume)
                .put("uploadedSize",accepted.uploadedSize).put("seedSeconds",accepted.seedSeconds))
            var last = options
            var exported = false
            while (true) {
                delay(750)
                val current = prefs()
                if (!current.getBoolean("torrentEnabled")) throw TransferFailure("Torrents disabled")
                if (last.toString() != current.toString()) {
                    if (last.getBoolean("torrentUpload") && !current.getBoolean("torrentUpload")) {
                        throw TransferFailure("Upload permission changed. Resume to apply.")
                    }
                    request(command("configure",id).put("preferences",current))
                    last = current
                }
                val status = inspect(id)
                val state = status.getString("state")
                if (state == "failed") throw TransferFailure("Torrent transfer failed")
                val finished = state == "complete" || state == "seeding"
                item.row = item.row.copy(
                    state = if (finished && !exported) "exporting" else state,
                    bytes = status.optLong("downloadedSize"), total = status.optLong("totalSize", item.row.total),
                    bytesPerSecond = status.optLong("bytesPerSecond"), uploadBytesPerSecond = status.optLong("uploadBytesPerSecond"),
                    uploadedSize = status.optLong("uploadedSize"), seedSeconds = status.optLong("seedSeconds"),
                    peers = status.optInt("peers"), seeds = status.optInt("seeds"),
                    ratio = status.optDouble("ratio",0.0))
                update()
                if (finished && !exported) {
                    val files = metadata.getJSONArray("files")
                    val selected = item.selected.toSet()
                    for (i in 0 until files.length()) {
                        val file = files.getJSONObject(i)
                        val index = file.getInt("index")
                        if (index !in selected || index in item.published) continue
                        val parts = file.getString("path").split('/')
                        require(parts.none { it.isEmpty() || it == "." || it == ".." || '\\' in it })
                        // Android can alias /data/data to /data/user/0. Resolve
                        // the app-owned base before checking untrusted components.
                        val base = root.canonicalFile
                        val directory = File(File(base, id), "payload")
                        val input = File(directory, parts.joinToString("/"))
                        require(input.canonicalFile == input && input.toPath().startsWith(directory.toPath()))
                        require(input.isFile && input.length() == file.getLong("size"))
                        val uri = destination.publish(parts.map { org.gribble.browser.engine.downloadName(it) }, input)
                        item.published[index] = uri.toString()
                        if (item.row.uri.isEmpty()) item.row = item.row.copy(uri = uri.toString())
                        update()
                    }
                    require(item.published.keys.containsAll(selected))
                    exported = true
                }
                if (state == "complete") return
                if (item.row.state == "seeding" && !continueSeeding(current.getInt("torrentActive"))) return
            }
        } finally {
            withContext(NonCancellable) { remove(id) }
        }
    }

    suspend fun close() = withContext(Dispatchers.IO) {
        lock.withLock {
            closed = true
            if (engine.isInitialized()) engine.value.close()
        }
    }
}
