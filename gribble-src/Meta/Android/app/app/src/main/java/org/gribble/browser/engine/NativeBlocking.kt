package org.gribble.browser.engine

import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.desktopBlocking
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.UUID

/** Browser-owned list data only. The temporary renderer never receives subscription URLs. */
internal data class NativeBlocking(
    private val policy: String, private val subscriptions: String, private val directory: File,
    private val starter: Boolean, private val widgets: String
) {
    companion object {
        fun capture(settings: UserSettings) = NativeBlocking(
            settings.desktopBlocking().apply { remove("localLists") }.toString(), settings.subscriptions,
            settings.filterDirectory, settings.starterFilters, GribbleFilter.widgetRules(settings)
        )
        fun folder(home: File) = home.resolve("XDG_DATA_HOME/Ladybird/ContentBlocking/Lists")
    }

    fun stage(home: File): JSONObject {
        val result = JSONObject(policy)
        val lists = JSONArray()
        result.put("localLists",lists)
        if (!result.getBoolean("enabled")) return result
        val target = folder(home)
        check(target.isDirectory || target.mkdirs())
        fun add(id: String, bytes: () -> ByteArray) {
            val file = target.resolve("$id.txt")
            if (!file.isFile) {
                val pending = File.createTempFile("staging-", ".tmp", target)
                try {
                    pending.writeBytes(bytes())
                    Files.move(pending.toPath(),file.toPath(),StandardCopyOption.ATOMIC_MOVE)
                } finally { pending.delete() }
            }
            lists.put(JSONObject().put("identifier",id).put("name",id).put("enabled",true))
        }
        if (starter) add("android-starter") { GribbleFilter.starterRules().toByteArray() }
        if (widgets.isNotEmpty()) add("android-widgets-${widgets.hashCode().toUInt()}") { widgets.toByteArray() }
        var remaining = 24 * 1024 * 1024
        for (list in FilterLists.saved(subscriptions)) {
            if (!list.enabled) continue
            require(list.size in 1..minOf(remaining,8 * 1024 * 1024))
            remaining -= list.size
            val id = UUID.fromString(list.id)
            require(id.toString() == list.id && list.updated >= 0)
            add("android-$id-${list.updated}") {
                list.file(directory).openRead().use { input ->
                    val data = FilterLists.read(input)
                    check(data.size == list.size)
                    data
                }
            }
        }
        return result
    }

    fun prune(home: File, applied: JSONObject) {
        val rows = applied.getJSONArray("localLists")
        val active = List(rows.length()) { rows.getJSONObject(it).getString("identifier") + ".txt" }.toSet()
        folder(home).listFiles()?.forEach {
            if (it.name.startsWith("android-") && it.name.endsWith(".txt") && it.name !in active) it.delete()
        }
    }
}
