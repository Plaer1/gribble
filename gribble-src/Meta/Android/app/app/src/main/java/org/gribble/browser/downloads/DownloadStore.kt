package org.gribble.browser.downloads

import android.app.DownloadManager
import android.content.Context
import android.net.Uri
import android.util.AtomicFile
import java.io.File
import java.util.UUID
import org.json.JSONArray
import org.json.JSONObject

internal data class DownloadRow(
    val id: String,
    val name: String,
    val state: String,
    val kind: String,
    val protocol: String = "",
    val error: String = "",
    val destination: String = "",
    val uri: String = "",
    val url: String = "",
    val bytes: Long = 0,
    val total: Long = -1,
    val bytesPerSecond: Long = 0,
    val uploadBytesPerSecond: Long = 0,
    val uploadedSize: Long = 0,
    val seedSeconds: Long = 0,
    val peers: Int = 0,
    val seeds: Int = 0,
    val ratio: Double = 0.0,
    val actions: Set<String> = emptySet(),
    val details: JSONObject = JSONObject(),
    val created: Long = System.currentTimeMillis(),
)

// Cookie and user-agent headers never enter the journal, snapshots or logs.
internal class Transfer(
    var row: DownloadRow,
    val source: String,
    val directory: String,
    val selected: List<Int> = emptyList(),
    val cookie: String? = null,
    val userAgent: String? = null,
) {
    val id get() = row.id
    @Volatile var validator = ""
    var task: kotlinx.coroutines.Job? = null
    var stop: (() -> Unit)? = null
    var force = false
    val published = mutableMapOf<Int, String>()

    fun snapshot(): JSONObject {
        val terminal = row.state in setOf("complete", "canceled")
        return JSONObject().apply {
            put("id", id)
            put("created", row.created)
            put("kind", row.kind)
            put("name", row.name)
            put("state", row.state)
            put("bytes", row.bytes)
            put("total", row.total)
            put("uploaded", row.uploadedSize)
            put("seedSeconds", row.seedSeconds)
            put("protocol", row.protocol)
            put("error", row.error)
            put("uri", row.uri)
            put("url", row.url)
            put("destination", row.destination)
            put("directory", directory)
            put("details", JSONObject().put("v1", row.details.optString("v1"))
                .put("v2", row.details.optString("v2"))
                .put("files", row.details.optJSONArray("files")))
            if (!terminal) {
                put("source", source)
                put("selected", JSONArray(selected))
                put("validator", validator)
                put("published", JSONObject(published.mapKeys { it.key.toString() }))
            }
        }
    }

    companion object {
        fun restore(data: JSONObject): Transfer {
            val kind = data.getString("kind")
            require(kind in setOf("torrent","http","blob"))
            val state = when (val value = data.getString("state")) {
                "complete", "failed", "canceled" -> value
                else -> if (kind == "blob") "canceled" else "paused"
            }
            val row = DownloadRow(UUID.fromString(data.getString("id")).toString(), data.getString("name"),
                state, kind, data.optString("protocol"), data.optString("error"), data.optString("destination"),
                data.optString("uri"), data.optString("url"), data.optLong("bytes"), data.optLong("total", -1),
                created = data.optLong("created"), uploadedSize = data.optLong("uploaded"),
                seedSeconds = data.optLong("seedSeconds"), details = data.optJSONObject("details") ?: JSONObject())
            val files = data.optJSONArray("selected") ?: JSONArray()
            return Transfer(row, data.optString("source"), data.optString("directory"), List(files.length()) { files.getInt(it) }).apply {
                validator = data.optString("validator")
                data.optJSONObject("published")?.let { items ->
                    for (index in items.keys()) published[index.toInt()] = items.getString(index)
                }
            }
        }
    }
}

internal class DownloadStore(context: Context) {
    private val file = AtomicFile(File(context.noBackupFilesDir, "download-queue.json"))
    private val manager = checkNotNull(context.getSystemService(DownloadManager::class.java))

    fun read(): JSONObject = if (file.baseFile.exists()) JSONObject(file.readFully().decodeToString()) else JSONObject()
    fun write(data: JSONObject) {
        val output = file.startWrite()
        try {
            output.write(data.toString().encodeToByteArray())
            file.finishWrite(output)
        } catch (error: Exception) {
            file.failWrite(output)
            throw error
        }
    }

    // Existing transfers remain owned by DownloadManager. Removing one via its
    // API can delete the payload. Hide the ID locally when clearing history.
    fun legacy(): List<DownloadRow> = checkNotNull(manager.query(DownloadManager.Query())).use { cursor ->
        val id = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_ID)
        val title = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_TITLE)
        val status = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_STATUS)
        val bytes = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_BYTES_DOWNLOADED_SO_FAR)
        val total = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_TOTAL_SIZE_BYTES)
        val last = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_LAST_MODIFIED_TIMESTAMP)
        val local = cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_LOCAL_URI)
        buildList {
            while (cursor.moveToNext()) {
                val identity = cursor.getLong(id)
                val state = when (cursor.getInt(status)) {
                    DownloadManager.STATUS_PENDING -> "queued"
                    DownloadManager.STATUS_RUNNING -> "running"
                    DownloadManager.STATUS_PAUSED -> "paused"
                    DownloadManager.STATUS_SUCCESSFUL -> "complete"
                    else -> "failed"
                }
                val name = cursor.getString(local)?.let(Uri::parse)?.takeIf { it.scheme == "file" }?.lastPathSegment
                    ?: cursor.getString(title).orEmpty()
                val uri = if (state == "complete") manager.getUriForDownloadedFile(identity)?.toString().orEmpty() else ""
                add(DownloadRow("system:$identity", name, state, "system", uri = uri,
                    bytes = cursor.getLong(bytes).coerceAtLeast(0L), total = cursor.getLong(total),
                    created = cursor.getLong(last), actions = if (state in setOf("complete","failed")) setOf("remove") else emptySet()))
            }
        }
    }
}
