package org.gribble.browser.model

import android.graphics.Bitmap
import android.graphics.Canvas
import androidx.compose.runtime.*
import org.gribble.browser.engine.GribbleEngineBox.Tab

internal class TabController(private val model: BrowserModel) {
    private val prefs get() = model.settings
    private val recent = linkedSetOf<Int>()
    private val opener = mutableMapOf<Int,Int>()
    private val lastUsed = mutableMapOf<Int,Long>()
    var pins by mutableStateOf(emptySet<Int>())
        private set
    var selection by mutableStateOf(emptySet<Int>())
        private set
    data class Close(val ids: Set<Int>, val stack: Int?)
    var pending by mutableStateOf<Close?>(null)
        private set

    private val aliases = mutableStateMapOf<Int,String>()
    var previewing by mutableStateOf<Int?>(null)
    var namingStack by mutableStateOf<Int?>(null)
    var renaming by mutableStateOf<Int?>(null)
    var editingAddress by mutableStateOf<Int?>(null)
    fun alias(id: Int) = aliases[id]
    fun display(tab: Tab) = aliases[tab.id] ?: tab.title
    fun rename(id: Int, value: String) {
        if (model.tabs.none { it.id == id } || value.length > 256) return
        val title = if (value == " ") value else value.trim()
        if (title.isEmpty()) aliases.remove(id) else aliases[id] = title
    }

    fun doubleTap(id: Int) {
        if (selection.isNotEmpty() || model.tabs.none { it.id == id }) return
        when {
            prefs.inlineTabAddress -> {
                val sheet = model.showTabsSheet
                if (model.activeTabId != id) model.selectTab(id)
                model.showTabsSheet = sheet
                editingAddress = id
            }
            prefs.doubleTapTab == "rename" -> renaming = id
            prefs.doubleTapTab == "close" -> requestClose(setOf(id))
            else -> tap(id)
        }
    }

    fun submitTabAddress(id: Int, input: String) {
        if (editingAddress != id || id != model.activeTabId || model.tabs.none { it.id == id }) return
        if (model.submitQuery(input,address=true)) {
            editingAddress = null
            model.showTabsSheet = false
        }
    }

    val strip: List<Tab> get() {
        val groups = model.stacks.mapIndexed { index, stack -> stack.id to index }.toMap()
        return model.tabs.sortedWith(compareBy<Tab> { groups[it.stackId] ?: Int.MAX_VALUE }.thenBy { it.id !in pins })
    }

    fun removed(remaining: Set<Int>) {
        aliases.keys.retainAll(remaining)
        if (previewing !in remaining) previewing=null
        if (renaming !in remaining) renaming = null
        if (editingAddress !in remaining) editingAddress = null
        recent.retainAll(remaining)
        lastUsed.keys.retainAll(remaining)
        opener.entries.removeAll { it.key !in remaining || it.value !in remaining }
        pins = pins.intersect(remaining)
        selection = selection.intersect(remaining)
        previews.keys.removeAll { it !in remaining }
        val previous = cycle.indexOf(highlight)
        cycle = cycle.filter { it in remaining }
        if (cycle.isEmpty()) end()
        else if (highlight !in cycle) highlight = cycle[previous.coerceIn(0,cycle.lastIndex)]
    }

    fun pin(id: Int, enabled: Boolean) {
        pins = if (enabled) pins + id else pins - id
    }

    fun used(id: Int) {
        recent.remove(id)
        recent.add(id)
        lastUsed[id] = System.currentTimeMillis()
    }

    fun timestamp(id: Int) = lastUsed.getOrPut(id) { System.currentTimeMillis() }
    fun restore(id: Int, pinned: Boolean, time: Long) {
        if (pinned) pin(id,true)
        if (time > 0) lastUsed[id] = time
    }

    fun latest(ids: Collection<Int>) = recent.lastOrNull { it in ids } ?: ids.maxByOrNull { lastUsed[it] ?: 0L }

    fun inserted(id: Int, source: Int?, duplicate: Boolean) {
        timestamp(id)
        if (source != null && source != id) opener[id] = source
        val mode = if (duplicate) prefs.duplicatePosition else prefs.tabPosition
        val parent = model.tabs.firstOrNull { it.id == id }?.stackId ?: return
        val siblings = model.tabs.filter { it.id != id && it.stackId == parent }
        val anchor = when(mode) {
            "after-active" -> siblings.find { it.id == model.activeTabId }?.id
            "after-related" -> {
                val origin = source ?: model.activeTabId
                // Appending after the last related tab preserves link-opening order.
                siblings.lastOrNull { it.id == origin || (source != null && opener[it.id] == source) }?.id
            }
            "next-to-original" -> siblings.find { it.id == source }?.id
            else -> null // Last and stack-related append within the requested parent.
        }
        if (anchor != null) model.engine.placeAfter(id,anchor)
    }

    fun tap(id: Int) {
        when {
            selection.isNotEmpty() -> toggle(id)
            prefs.activeToPrevious && model.activeTabId == id -> model.selectTab(latest(strip.map { it.id } - id) ?: id)
            else -> model.selectTab(id)
        }
    }

    fun toggle(id: Int) {
        if (!prefs.multiSelect) return
        selection = when {
            id in selection -> selection-id
            selection.isEmpty() && prefs.includeActive -> setOf(id,model.activeTabId)
            else -> selection+id
        }
    }

    fun clearSelection() { selection=emptySet() }
    fun selectAll() { selection=strip.map { it.id }.toSet() }
    fun groupSelected() {
        if (selection.isEmpty()) return
        model.groupTabs(selection)
        clearSelection()
    }

    private fun successor(ids: Set<Int>): Int? {
        val active = model.activeTabId
        if (active !in ids) return null
        model.tiledIds.firstOrNull { it !in ids }?.let { return it }
        // Capture the group before the engine removes its last member.
        val ordered = strip
        val parent = model.activeTab?.stackId ?: 0
        val siblings = ordered.filter { it.stackId == parent && it.id !in ids }
        val order = ordered.map { it.id }
        val rest = if (parent != 0 && siblings.isNotEmpty()) siblings.map { it.id }
            else order.filterNot { it in ids }
        if (prefs.relatedOnClose) {
            opener[active]?.takeIf { it in rest }?.let { return it }
            latest(rest.filter { opener[it] == active })?.let { return it }
        }
        val i = order.indexOf(active)
        val eligible = rest.toSet()
        val right = order.drop(i+1).firstOrNull { it in eligible }
        val left = order.take(i.coerceAtLeast(0)).lastOrNull { it in eligible }
        return when(prefs.afterClose) {
            "left-in-tab-order" -> left ?: right
            "recently-used" -> latest(rest) ?: right ?: left
            else -> right ?: left
        }
    }

    fun requestClose(ids: Set<Int>, stack: Int? = null) {
        val existing = ids.intersect(model.tabs.map { it.id }.toSet())
        val action = Close(existing,stack)
        if (prefs.confirmTabs && existing.size >= (prefs.confirmCount.toIntOrNull() ?: 10).coerceIn(1,9999))
            pending=action
        else close(action)
    }

    fun endPrivateSession() {
        val ids=model.tabs.filter { it.isPrivate }.map { it.id }.toSet()
        if (ids.isNotEmpty()) pending=Close(ids,null)
    }

    fun resolveClose(confirm: Boolean) {
        val action = pending ?: return
        pending=null
        if (confirm) close(action)
    }

    private fun close(action: Close) {
        val closing = model.tabs.filter { it.id in action.ids }
        val next = successor(action.ids)
        val sheet = model.showTabsSheet
        if (next != null) {
            model.selectTab(next)
            model.showTabsSheet=sheet
        }
        closing.sortedBy { it.id == model.activeTabId }.forEach {
            if (!it.isPrivate && it.url.startsWith("https://")) model.noteClosedTab(it.url,gribble=it.native)
            model.engine.closeTab(it.id)
        }
        action.stack?.let { model.engine.closeStack(it,true) }
        clearSelection()
        if (model.tabs.isEmpty() && closing.isNotEmpty()) {
            if (prefs.keepOpen) model.newTab("") else model.quitApp()
        }
    }

    private val previews = mutableStateMapOf<Int,Bitmap>()
    fun clearPreviews() = previews.clear()
    fun preview(tab: Tab): Bitmap? = if (tab.isPrivate) null else previews[tab.id]
    fun forgetPreview(id: Int) { previews.remove(id) }
    fun capture() {
        if (!prefs.keepSnapshots) return
        val tab = model.activeTab ?: return
        if (tab.native || tab.sleeping || tab.isPrivate || !tab.url.startsWith("https://")) return
        val view = model.engine.webViewForTab(tab.id) ?: return
        if (!view.isShown || view.width <= 0 || view.height <= 0 || view.url != tab.url) return
        val image = runCatching {
            val scale = 320f/view.width
            Bitmap.createBitmap(320,(view.height*scale).toInt().coerceIn(1,360),Bitmap.Config.ARGB_8888).also {
                val canvas = Canvas(it)
                canvas.scale(scale,scale)
                canvas.translate(-view.scrollX.toFloat(),-view.scrollY.toFloat())
                view.draw(canvas)
            }
        }.getOrNull() ?: return
        if (previews.size >= 16 && tab.id !in previews) {
            previews.keys.minByOrNull { lastUsed[it] ?: 0 }?.let { previews.remove(it) }
        }
        previews[tab.id]=image
    }

    var cycle by mutableStateOf(emptyList<Int>())
        private set
    var highlight by mutableIntStateOf(-1)
        private set
    var keyboard by mutableStateOf(false)
        private set
    fun order(): List<Int> {
        val ids = strip.map { it.id }.filterNot { it in pending?.ids.orEmpty() }
        if (prefs.cycleOrder != "recently-used") return ids
        val valid = ids.toSet()
        return (recent.reversed().filter { it in valid } + ids.sortedByDescending { lastUsed[it] ?: 0L }).distinct()
    }
    fun inactive(id: Int,now: Long = System.currentTimeMillis()) =
        id != model.activeTabId && now-timestamp(id) >= (prefs.inactiveDays.toIntOrNull() ?: 30).coerceIn(1,3650)*86400000L

    fun step(delta: Int, ids: List<Int> = cycle) {
        if (ids.isEmpty()) return
        val index = ids.indexOf(highlight)
        highlight = ids[if (index<0) 0 else (index+delta).mod(ids.size)]
    }
    fun pointAt(id: Int) {
        if (id in cycle) highlight=id
    }
    fun switch(delta: Int) {
        val ids = order()
        if (ids.isNotEmpty()) model.selectTab(ids[(ids.indexOf(model.activeTabId)+delta).mod(ids.size)])
    }
    fun begin(fromKeyboard: Boolean, delta: Int = 1, filter: Set<Int>? = null) {
        if (cycle.isNotEmpty()) { step(delta); return }
        clearSelection()
        if (model.tabs.isEmpty()) return
        if (fromKeyboard && !prefs.showCycler) { switch(delta); return }
        capture()
        model.showTabsSheet=false
        model.showMenu=false
        keyboard=fromKeyboard
        cycle=order().filter { filter == null || it in filter }
        if (cycle.isEmpty()) return end()
        highlight=model.activeTabId.takeIf { it in cycle } ?: cycle.first()
        if (fromKeyboard) step(delta)
    }
    fun end(id: Int = -1) {
        val commit = id in cycle && id !in pending?.ids.orEmpty()
        cycle=emptyList()
        highlight=-1
        keyboard=false
        if (commit) model.selectTab(id)
    }
}
