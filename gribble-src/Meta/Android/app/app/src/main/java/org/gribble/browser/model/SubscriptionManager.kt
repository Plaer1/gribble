package org.gribble.browser.model

import org.gribble.browser.uiText
import android.content.Context
import android.net.Uri
import androidx.compose.runtime.*
import kotlinx.coroutines.*
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.*

class SubscriptionManager(private val context: Context,private val prefs: UserSettings,
                          private val scope: CoroutineScope,private val engine: GribbleEngineBox) {
    var busy by mutableStateOf(false)
        private set
    var status by mutableStateOf("")
        private set
    private val rows get() = FilterLists.saved(prefs.subscriptions)

    private fun runOperation(message: String, work: suspend () -> String) {
        if (busy) return
        busy = true
        status = message
        scope.launch {
            try {
                status = work()
            } catch (cancel: CancellationException) {
                throw cancel
            } catch (error: Exception) {
                status = error.message ?: uiText("List update failed.")
            } finally {
                busy = false
            }
        }
    }

    fun enable(row: Subscription,enabled: Boolean) {
        if (busy) return
        FilterLists.persist(prefs,rows.map { if (it.id==row.id) it.copy(enabled=enabled) else it })
        engine.updateViews()
    }

    fun remove(row: Subscription) {
        runOperation(uiText("Removing list…")) {
            FilterLists.persist(prefs,rows.filterNot { it.id==row.id })
            engine.updateViews()
            withContext(Dispatchers.IO) {
                GribbleFilter.ready()
                row.file(prefs.filterDirectory).delete()
            }
            uiText("Removed %1", row.source.title)
        }
    }

    fun importFile(uri: Uri) {
        runOperation(uiText("Reading local filter list…")) {
            val title = uri.lastPathSegment?.substringAfterLast('/')?.take(96)?.ifBlank { null } ?: "Local filters"
            val source = FilterSource(title,"Local",listOf("Local file"),emptyList())
            val current = rows
            require(current.none { it.source==source }) { uiText("A file with this name is already installed. Remove it before importing again.") }
            val entry = withContext(Dispatchers.IO) {
                val data = requireNotNull(context.contentResolver.openInputStream(uri)).use(FilterLists::read)
                FilterLists.install(prefs.filterDirectory,current,source,data)
            }
            FilterLists.persist(prefs,current+entry)
            engine.updateViews()
            uiText("Imported %1", title)
        }
    }

    private val allowed get() = prefs.automaticConnections && prefs.autoFilters && prefs.blockContent

    fun checkForUpdates() {
        val retry = (prefs.filterRetryAt.toLongOrNull() ?: 0L) - System.currentTimeMillis()
        if (allowed && retry !in 1..3_600_000L) refresh(automatic = true)
    }

    private suspend fun defaults(current: List<Subscription>): List<FilterSource> {
        if (!prefs.starterFilters || prefs.pendingFilters == "[]") return emptyList()
        val pending = prefs.pendingFilters
        // Older automatic installs contain the pair. A single row could mean a deliberate deletion.
        if (pending.isEmpty() && !prefs.needsDefaultFilters &&
            !(current.size == 2 && current.all { it.enabled && "uBO" in it.source.owners } &&
                current.map { it.source.title }.toSet() == setOf("EasyList", "EasyPrivacy"))) return emptyList()
        val wanted = pending.takeIf { it.isNotEmpty() }?.let {
            val names = org.json.JSONArray(it)
            List(names.length()) { i -> names.getString(i) }.toSet()
        }
        return withContext(Dispatchers.IO) {
            FilterLists.catalog(context, recommendedOnly = true)
                .sortedBy { when (it.title) { "EasyList" -> 0; "EasyPrivacy" -> 1; else -> 2 } }
                .distinctBy { it.title }
                .filter { item -> (wanted == null || item.title in wanted) && current.none {
                    it.source.title == item.title || it.source.urls.any(item.urls::contains)
                } }
        }
    }

    fun refresh(source: FilterSource? = null, automatic: Boolean = false) {
        val previous = status
        runOperation(uiText("Checking lists…")) {
            val current = rows.toMutableList()
            val missing = if (source == null) defaults(current) else emptyList()
            val now = System.currentTimeMillis()
            val sources = if (source != null) listOf(source) else missing + withContext(Dispatchers.IO) {
                current.filter { it.enabled && it.source.urls.isNotEmpty() &&
                    (!automatic || now - it.updated !in 0 until 86_400_000L ||
                        it.file(prefs.filterDirectory).baseFile.length() != it.size.toLong())
                }.map { it.source }
            }
            if (sources.isEmpty()) return@runOperation if (automatic) previous else uiText("No enabled subscriptions to update.")
            val pending = missing.map { it.title }.toMutableList()
            fun savePending() {
                if (missing.isNotEmpty()) prefs.pendingFilters = org.json.JSONArray(pending).toString()
            }
            savePending()
            val failures = mutableListOf<String>()
            var updated = 0
            for ((index,item) in sources.withIndex()) {
                if (automatic && !allowed) break
                status = "${index+1} / ${sources.size} · ${item.title}"
                try {
                    val data = withContext(Dispatchers.IO) { FilterLists.download(item) }
                    if (automatic && !allowed) break
                    val next = withContext(Dispatchers.IO) {
                        FilterLists.install(prefs.filterDirectory,current,item,data)
                    }
                    current.removeAll { it.id == next.id }
                    current.add(next)
                    FilterLists.persist(prefs,current)
                    if (pending.remove(item.title)) savePending()
                    updated++
                    if (updated == 2 && missing.isNotEmpty()) engine.updateViews()
                } catch (cancel: CancellationException) { throw cancel }
                catch (error: Exception) { failures.add("${item.title} · ${error.message}") }
            }
            if (source == null) prefs.filterRetryAt = if (failures.isEmpty()) "0" else (System.currentTimeMillis()+3_600_000L).toString()
            if (updated > 0) engine.updateViews()
            if (failures.isEmpty()) uiText("Updated %1 lists", updated) else uiText("%1 failed. %2", failures.size, failures.first())
        }
    }
}
