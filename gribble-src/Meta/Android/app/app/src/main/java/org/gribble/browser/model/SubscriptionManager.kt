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

    fun checkOnLaunch() {
        if (prefs.automaticConnections && prefs.autoFilters && prefs.blockContent &&
            System.currentTimeMillis() - prefs.lastFilterCheck.toLong() >= 86400000L) refresh()
    }

    fun refresh(source: FilterSource? = null) {
        runOperation(uiText("Checking lists…")) {
            val current = rows.toMutableList()
            val sources = source?.let { listOf(it) } ?: current.filter { it.enabled && it.source.urls.isNotEmpty() }.map { it.source }
            if (sources.isEmpty()) return@runOperation uiText("No enabled subscriptions to update.")
            val failures = mutableListOf<String>()
            for ((index,item) in sources.withIndex()) {
                status = "${index+1} / ${sources.size} · ${item.title}"
                try {
                    val next = withContext(Dispatchers.IO) {
                        FilterLists.install(prefs.filterDirectory,current,item,FilterLists.download(item))
                    }
                    current.removeAll { it.id==next.id }
                    current.add(next)
                    FilterLists.persist(prefs,current)
                } catch (cancel: CancellationException) { throw cancel }
                catch (error: Exception) { failures.add("${item.title} · ${error.message}") }
            }
            if (source==null) prefs.lastFilterCheck = System.currentTimeMillis().toString()
            if (failures.size != sources.size) engine.updateViews()
            if (failures.isEmpty()) uiText("Updated %1 lists", sources.size) else uiText("%1 failed. %2", failures.size, failures.first())
        }
    }
}
