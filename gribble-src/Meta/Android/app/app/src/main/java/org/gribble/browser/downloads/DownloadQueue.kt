package org.gribble.browser.downloads

import android.content.Context
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.Uri
import android.os.BatteryManager
import android.widget.Toast
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import okhttp3.HttpUrl.Companion.toHttpUrl
import org.gribble.browser.engine.downloadName
import org.gribble.browser.uiText
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.UUID

internal fun downloadRestriction(p: JSONObject, online: Boolean, wifi: Boolean, metered: Boolean,
                                 roaming: Boolean, charging: Boolean): String? = when {
    !online -> "Offline"
    p.optBoolean("wifiOnly") && !wifi -> "Wi-Fi required"
    !p.optBoolean("allowMetered", true) && metered -> "Metered network"
    !p.optBoolean("allowRoaming") && roaming -> "Roaming"
    p.optBoolean("chargingOnly") && !charging -> "Connect a charger"
    else -> null
}

/** All commands and row mutations run on the main thread. Disk, native engine
 * and provider calls run off-thread. Each private session gets a fresh root. */
internal class DownloadQueue private constructor(private val context: Context, private val privateSession: Boolean) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private val root = File(context.noBackupFilesDir, if (privateSession) "private-downloads-${UUID.randomUUID()}" else "transfers")
    private val store = DownloadStore(context)
    private val torrents = TorrentTransfers(context, root, privateSession)
    private val records = mutableListOf<Transfer>()
    private val hidden = mutableSetOf<String>()
    private var legacy = emptyList<DownloadRow>()
    private val state = MutableStateFlow(emptyList<DownloadRow>())
    val rows: StateFlow<List<DownloadRow>> = state
    private val restored = CompletableDeferred<Unit>()
    private val persistence = Mutex()
    private val accepting = Mutex()
    private var revision = 0L
    private var poll: Job? = null
    private var legacyPoll: Job? = null
    private var closed = false
    private var ready = false
    private var canPersist = true
    private fun prefs() = DownloadSettings.read(context, privateSession)
    private fun active() = records.any { it.row.kind != "blob" && it.row.state in moving }

    init {
        scope.launch {
            val saved = withContext(Dispatchers.IO) {
                root.mkdirs()
                if (privateSession) null else runCatching {
                    val journal = store.read()
                    val jobs = journal.optJSONArray("jobs") ?: JSONArray()
                    val keep = (0 until jobs.length()).map { jobs.getJSONObject(it).getString("id") }.toSet()
                    // No new regular jobs can start before restore. Discard
                    // metadata previews interrupted by process death.
                    root.listFiles()?.filter { it.name !in keep && runCatching { UUID.fromString(it.name) }.isSuccess }
                        ?.forEach { it.deleteRecursively() }
                    journal
                }.getOrElse { canPersist = false; null }
            }
            saved?.optJSONArray("hidden")?.let { list -> for (i in 0 until list.length()) hidden.add(list.optString(i)) }
            val resume = prefs().optBoolean("torrentResume")
            val list = saved?.optJSONArray("jobs") ?: JSONArray()
            val old = (0 until list.length()).mapNotNull { i ->
                runCatching {
                    val value = list.getJSONObject(i)
                    Transfer.restore(value).also {
                        if (it.row.kind == "torrent" && resume && value.optString("state") in moving)
                            it.row = it.row.copy(state = "queued")
                    }
                }.getOrNull()
            }
            // Include earlier system-managed transfers in the first scheduling pass.
            if (!privateSession) legacy = withContext(Dispatchers.IO) {
                runCatching { store.legacy() }.getOrDefault(emptyList())
            }
            records.addAll(0, old)
            if (old.any { it.row.state == "queued" }) DownloadService.begin(context)
            ready = true
            restored.complete(Unit)
            if (!canPersist) Toast.makeText(context,uiText("Could not load downloads"),Toast.LENGTH_LONG).show()
            if (legacy.any { it.state in moving || it.state == "paused" }) refresh()
            changed()
        }
    }

    private fun persist() {
        if (!ready || privateSession || !canPersist) return
        val version = ++revision
        scope.launch {
            persistence.withLock {
                if (version != revision) return@withLock
                val data = JSONObject().put("version",1).put("hidden",JSONArray(hidden.toList()))
                    .put("jobs",JSONArray(records.map(Transfer::snapshot)))
                val ok = withContext(Dispatchers.IO) { runCatching { store.write(data) }.isSuccess }
                if (!ok) {
                    canPersist = false
                    Toast.makeText(context,uiText("Could not save download history"),Toast.LENGTH_LONG).show()
                }
            }
        }
    }

    private fun actions(item: Transfer): Set<String> = buildSet {
        val row = item.row
        if (row.kind == "blob") {
            add(if (row.state == "running") "cancel" else "remove")
            return@buildSet
        }
        if (item.task != null && row.state !in moving) return@buildSet
        when (row.state) {
            "queued" -> addAll(listOf("pause","forceStart","cancel","up","down"))
            "exporting" -> if (row.kind == "torrent") add("pause")
            "resolving","checking","running","seeding" -> addAll(listOf("pause","cancel"))
            "paused" -> addAll(listOf("resume","cancel","remove"))
            "failed" -> addAll(listOf("retry","remove"))
            "complete","canceled" -> add("remove")
        }
    }

    private fun emit() {
        state.value = records.map { it.row.copy(actions = actions(it)) } + legacy.filterNot { it.id in hidden }
    }

    private fun changed() {
        if (closed) return
        emit()
        persist()
        if (!ready || poll?.isActive == true || !active()) return
        poll = scope.launch(start = CoroutineStart.LAZY) {
            while (active()) {
                val options = prefs()
                val reason = restricted(options)
                if (reason != null) {
                    pauseAll(reason)
                    break
                }
                pump(options)
                if (active()) delay(750)
            }
        }
        poll?.start()
    }

    private fun restricted(p: JSONObject): String? {
        val cm = checkNotNull(context.getSystemService(ConnectivityManager::class.java))
        // Read transport, roaming and metering from the same network. The
        // active network can change between two ConnectivityManager calls.
        val net = cm.getNetworkCapabilities(cm.activeNetwork) ?: return "Offline"
        return downloadRestriction(p,
            online = net.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET),
            wifi = net.hasTransport(NetworkCapabilities.TRANSPORT_WIFI),
            metered = !net.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED),
            roaming = !net.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_ROAMING),
            charging = !p.optBoolean("chargingOnly") || checkNotNull(context.getSystemService(BatteryManager::class.java)).isCharging)
    }

    private fun pump(options: JSONObject) {
        val jobs = JSONArray()
        val limits = options.getJSONObject("hostLimits")
        for (row in legacy) {
            if (row.state == "running")
                jobs.put(JSONObject().put("id",row.id).put("host","@system").put("state","running"))
        }
        for (item in records) {
            val row = item.row
            if (row.state !in moving) continue
            if (row.kind == "torrent" && row.state == "queued" && !options.getBoolean("torrentEnabled")) {
                item.row = row.copy(state = "paused", error = "Torrents disabled")
                emit()
                persist()
                continue
            }
            val host = if (row.kind == "http") {
                val url = item.source.toHttpUrl()
                url.topPrivateDomain() ?: url.host
            } else "@${row.kind}"
            // Forced jobs start below regardless of planner admission. Reserve
            // their slots first so the same pass cannot spend those slots twice.
            val state = when {
                row.state == "seeding" -> "seeding"
                row.state == "queued" && !item.force -> "queued"
                else -> "running"
            }
            jobs.put(JSONObject().put("id",row.id).put("kind",row.kind).put("host",host).put("state",state))
        }
        val result = TorrentBridge.plan(JSONObject().put("operation","schedule").put("jobs",jobs)
            .put("globalLimit",options.getInt("globalLimit")).put("perHostLimit",options.getInt("perHostLimit"))
            .put("hostLimits",limits).put("torrentLimit",options.getInt("torrentActive")))
        val ids = result.optJSONArray("readyIds") ?: return pauseAll("Download scheduling failed")
        val start = (0 until ids.length()).map { ids.getString(it) }.toSet()
        for (item in records.toList()) {
            if (item.row.state == "queued" && item.task == null && (item.force || item.id in start)) {
                item.force = false
                run(item, options)
            }
        }
    }

    private fun run(item: Transfer, options: JSONObject) {
        val torrent = item.row.kind == "torrent"
        item.row = item.row.copy(state = if (torrent) "resolving" else "running",error = "")
        item.task = scope.launch(start = CoroutineStart.LAZY) {
            try {
                if (torrent) {
                    var written = item.published.size
                    var lastCheckpoint = android.os.SystemClock.elapsedRealtime()
                    torrents.run(item, continueSeeding = { limit ->
                        // Match desktop. Completed seeds have their own pool.
                        records.asSequence().filter { it.row.state == "seeding" }.take(limit).any { it === item }
                    }) {
                        emit()
                        val now = android.os.SystemClock.elapsedRealtime()
                        if (written != item.published.size ||
                            (options.getBoolean("torrentUpload") && now - lastCheckpoint >= 10_000)) {
                            lastCheckpoint = now
                            persist()
                            written = item.published.size
                        }
                    }
                } else {
                    val output = DownloadDestination(context, item.directory, privateSession)
                    val partial = File(root, item.id + "/partial")
                    withContext(Dispatchers.IO) {
                        output.checkAccess()
                        partial.parentFile!!.mkdirs()
                    }
                    var lastValidator = item.validator
                    item.downloadHttp(partial, options) { size,total,speed ->
                        item.row = item.row.copy(bytes = size, total = total, bytesPerSecond = speed)
                        if (item.validator != lastValidator) {
                            lastValidator = item.validator
                            persist()
                        }
                        emit()
                    }
                    item.row = item.row.copy(state = "exporting")
                    emit()
                    val uri = output.publish(listOf(item.row.name), partial)
                    item.row = item.row.copy(uri = uri.toString())
                }
                item.row = item.row.copy(state = "complete")
                if (!privateSession && prefs().getBoolean("completionNotifications"))
                    DownloadService.finished(context,item.row,prefs().getBoolean("soundNotifications"))
            } catch (error: CancellationException) {
                throw error
            } catch (error: Exception) {
                ensureActive()
                item.row = item.row.copy(state = "failed", error = when (error) {
                    is TransferFailure -> error.message.orEmpty()
                    is SecurityException -> "Choose your download folder again"
                    else -> "Transfer failed. Check storage and connectivity."
                })
            } finally {
                item.task = null
                item.row = item.row.copy(bytesPerSecond = 0, uploadBytesPerSecond = 0)
                if (item.row.state == "complete" || item.row.state == "canceled") dropStaging(item)
                changed()
            }
        }
        item.task?.start()
        changed()
    }

    private fun dropStaging(item: Transfer) {
        scope.launch(Dispatchers.IO) { File(root,item.id).deleteRecursively() }
    }

    fun refresh() {
        emit()
        if (privateSession || legacyPoll?.isActive == true) return
        legacyPoll = scope.launch {
            do {
                legacy = withContext(Dispatchers.IO) { runCatching { store.legacy() }.getOrDefault(emptyList()) }
                emit()
                if (legacy.none { it.state in moving || it.state == "paused" }) break
                delay(2000)
            } while (true)
        }
    }

    fun clearHistory(since: Long) {
        scope.launch {
            restored.await()
            if (!privateSession) legacy = withContext(Dispatchers.IO) { runCatching { store.legacy() }.getOrDefault(legacy) }
            hidden.addAll(legacy.filter { it.created >= since && "remove" in it.actions }.map { it.id })
            records.removeAll { item ->
                val remove = item.row.created >= since && item.task == null &&
                    item.row.state in setOf("failed", "complete", "canceled")
                if (remove) dropStaging(item)
                remove
            }
            changed()
        }
    }

    fun action(id: String, action: String) {
        if (action == "remove" && legacy.any { it.id == id && action in it.actions }) {
            hidden.add(id)
            return changed()
        }
        val item = records.find { it.id == id } ?: return
        if (action !in actions(item)) return
        when (action) {
            "pause","cancel" -> {
                val bytesSaved = item.row.kind == "torrent" && item.selected.isNotEmpty() &&
                    item.published.keys.containsAll(item.selected)
                item.row = item.row.copy(state = when {
                    action == "pause" -> "paused"
                    bytesSaved -> "complete"
                    else -> "canceled"
                })
                item.stop?.invoke()
                item.task?.cancel()
                if (item.task == null && action == "cancel") dropStaging(item)
            }
            "resume","forceStart","retry" -> {
                item.row = item.row.copy(state = "queued",error = "")
                item.force = action == "forceStart"
                DownloadService.begin(context)
            }
            "remove" -> { records.remove(item); dropStaging(item) }
            "up","down" -> {
                val index = records.indexOf(item)
                val to = index + if (action == "up") -1 else 1
                if (to in records.indices) records.add(to, records.removeAt(index))
            }
        }
        changed()
    }

    private fun pauseAll(reason: String) {
        for (item in records.toList()) {
            if ("pause" !in actions(item)) continue
            item.row = item.row.copy(error = reason)
            action(item.id, "pause")
        }
    }

    fun enqueueHttp(url: String, name: String, directory: String, startPaused: Boolean, cookie: String? = null, userAgent: String? = null) {
        val address = url.toHttpUrl()
        require(address.isHttps && address.username.isEmpty() && address.password.isEmpty() && url.length <= 65536)
        val candidate = JSONObject().put("url",url).put("filename",downloadName(name))
        val renamed = TorrentBridge.plan(JSONObject().put("operation","rename").put("candidates",JSONArray().put(candidate))
            .put("mask",prefs().getString("mask")))
        val leaf = renamed.optJSONArray("files")?.optJSONObject(0)?.optString("relativePath")?.takeIf { it.isNotBlank() }
            ?: throw IllegalArgumentException("Invalid download mask")
        val row = DownloadRow(UUID.randomUUID().toString(), downloadName(leaf), if (startPaused) "paused" else "queued",
            "http", url = url, destination = directory)
        records.add(Transfer(row,url,directory,cookie = cookie,userAgent = userAgent))
        if (!startPaused) DownloadService.begin(context)
        changed()
    }

    fun startBlob(name: String, size: Long, directory: String, stop: () -> Unit): String {
        val row = DownloadRow(UUID.randomUUID().toString(),name,"running","blob",total = size,destination = directory)
        records.add(Transfer(row,"",directory).also { it.stop = stop })
        changed()
        return row.id
    }

    fun blobProgress(id: String, bytes: Long) {
        val item = records.firstOrNull { it.id == id } ?: return
        item.row = item.row.copy(bytes = bytes)
        emit()
    }

    fun blobDone(id: String, uri: Uri?, failed: Boolean) {
        val item = records.firstOrNull { it.id == id } ?: return
        item.stop = null
        item.row = item.row.copy(uri = uri?.toString().orEmpty(),state = when {
            uri != null -> "complete"
            failed -> "failed"
            else -> "canceled"
        })
        changed()
    }

    suspend fun preview(source: String): String {
        restored.await()
        if (source.startsWith("magnet:",true)) {
            require(parseMagnet(source) != null)
            restricted(prefs())?.let { throw TransferFailure(it) }
        }
        return torrents.preview(source)
    }
    suspend fun status(token: String): JSONObject {
        if (torrents.isMagnet(token)) restricted(prefs())?.let {
            discard(token)
            throw TransferFailure(it)
        }
        return torrents.status(token)
    }
    fun discard(token: String) { scope.launch { torrents.discard(token) } }
    suspend fun enqueueTorrent(token: String, files: List<Int>, directory: String, startPaused: Boolean) {
        restored.await()
        accepting.withLock {
            val item = torrents.accept(token,files,directory,records,startPaused)
            check(!closed)
            records.add(item)
        }
        if (!startPaused) DownloadService.begin(context)
        changed()
    }

    companion object {
        private val moving = setOf("queued","resolving","checking","running","seeding","exporting")
        private var regular: DownloadQueue? = null
        private var temporary: DownloadQueue? = null
        private var cleaned = false

        fun get(context: Context, privateSession: Boolean = false): DownloadQueue {
            val app = context.applicationContext
            if (!cleaned) {
                cleaned = true
                val old = app.noBackupFilesDir.listFiles()?.filter { it.name.startsWith("private-downloads-") }.orEmpty()
                CoroutineScope(Dispatchers.IO).launch { old.forEach { it.deleteRecursively() } }
            }
            return if (privateSession) temporary ?: DownloadQueue(app,true).also { temporary = it }
            else regular ?: DownloadQueue(app,false).also { regular = it }
        }

        fun endPrivateSession() {
            DownloadSettings.endPrivateSession()
            val queue = temporary ?: return
            temporary = null
            queue.closed = true
            queue.restored.cancel()
            queue.records.forEach { it.stop?.invoke() }
            queue.scope.cancel()
            CoroutineScope(Dispatchers.IO).launch {
                queue.scope.coroutineContext.job.join()
                queue.torrents.close()
                queue.root.deleteRecursively()
            }
        }

        internal fun liveCount() = listOfNotNull(regular,temporary).sumOf { queue ->
            queue.records.count { it.row.kind != "blob" && it.row.state in moving }
        }

        internal fun pauseTransfers(reason: String) {
            regular?.pauseAll(reason)
            temporary?.pauseAll(reason)
        }
    }
}
