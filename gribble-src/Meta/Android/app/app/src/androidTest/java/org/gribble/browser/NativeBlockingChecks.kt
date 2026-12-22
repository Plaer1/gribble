package org.gribble.browser

import android.os.SystemClock
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.data.*
import java.nio.file.Files
import java.util.UUID

internal fun nativeBlockingChecks(model: BrowserModel, ui: (() -> Unit) -> Unit, await: (String, () -> Boolean) -> Unit) {
    val prefs = model.settings
    val tab = requireNotNull(model.engine.nativeTab)
    val source = FilterSource("Native test ${UUID.randomUUID()}","Local",emptyList(),emptyList())
    val list = FilterLists.install(prefs.filterDirectory,emptyList(),source,FilterLists.read("example.com##p".byteInputStream()))
    val home = Files.createTempDirectory(prefs.filterDirectory.toPath(),"check-").toFile()
    fun change(block: UserSettings.() -> Unit) {
        ui {
            model.endFind()
            prefs.block()
            model.engine.updateViews()
        }
        await("policy") { !tab.applyingFilters && tab.ready }
        check(tab === model.engine.nativeTab)
    }
    fun visible(label: String, expected: Boolean) {
        SystemClock.sleep(700)
        ui {
            model.beginFind()
            model.pageFind.edit("permission")
        }
        await(label) { model.pageFind.count != null }
        ui {
            val count = model.pageFind.count!!
            check(if (expected) count > 0 else count == 0) { "$label expected visible=$expected, count=$count" }
            model.endFind()
        }
    }
    try {
        change {
            filterLog = false
            model.updateContentBlocking(true)
            blockFacebook = true
            starterFilters = true
            blockCspReports = true
            disablePrefetching = true
            cosmeticFilters = true
            blockerExceptions = ""
            useMyFilters = true
            filterRules = ""
            dynamicRules = "example.com test.invalid * block"
            FilterLists.persist(this,listOf(list.copy(enabled=false)))
        }
        val folder = NativeBlocking.folder(home)
        val first = NativeBlocking.capture(prefs).stage(home)
        check(first.getBoolean("blockCspReports") && first.getBoolean("disablePrefetching"))
        check(folder.resolve("android-starter.txt").readLines().size == 15)
        check(folder.listFiles()!!.any { it.readText().contains("connect.facebook.net") })
        check(!first.toString().contains(list.id))
        await("CSP and prefetch flags") { tab.protections and 6 == 6 }
        visible("baseline",true)
        change { FilterLists.persist(this,listOf(list)) }
        val staged = NativeBlocking.capture(prefs).stage(home)
        check(folder.resolve("android-${list.id}-${list.updated}.txt").readText()=="example.com##p")
        check(!staged.toString().contains(source.title))
        visible("installed list",false)
        val updated = FilterLists.install(prefs.filterDirectory,listOf(list),source,FilterLists.read("example.com##.missing".byteInputStream()))
        change { FilterLists.persist(this,listOf(updated)) }
        visible("list replacement",true)
        val again = FilterLists.install(prefs.filterDirectory,listOf(updated),source,FilterLists.read("example.com##p".byteInputStream()))
        change { FilterLists.persist(this,listOf(again)) }
        visible("list reinstated",false)
        change { blockerExceptions = "example.com" }
        visible("exception",true)
        change { blockerExceptions = ""; FilterLists.persist(this,emptyList()); filterRules = "example.com##p" }
        visible("personal rule",false)
        change { useMyFilters = false }
        visible("personal off",true)
        change { useMyFilters = true }
        visible("personal on",false)
        change { model.updateContentBlocking(false) }
        visible("master off",true)
        val baseline = tab.blocked ?: error("Missing native count")
        val webViewCount = GribbleFilter.count.get()
        check(tab.log.rows.isEmpty())
        fun waitForLog() {
            await("request log") { !tab.log.busy }
            check(!tab.log.failed)
        }
        change {
            filterLog = true
            filterRules = "*\$stylesheet\n*\$image\n*\$script"
            blockCspReports = false
            disablePrefetching = false
            model.updateContentBlocking(true)
        }
        await("protections reset") { tab.protections and 6 == 0 }
        waitForLog()
        check(tab.log.rows.isEmpty())
        ui { model.openUrl("https://www.iana.org/domains/reserved") }
        await("network fixture") { !tab.loading && tab.url.contains("iana.org") && tab.title.contains("IANA",true) }
        await("blocked external resources") {
            tab.readBlockingCount()
            (tab.blocked ?: 0) > baseline
        }
        await("per-page count") { tab.pageBlocks.value > 0 }
        check(GribbleFilter.count.get() == webViewCount)
        SystemClock.sleep(400)
        ui { tab.refreshLog() }
        waitForLog()
        val entries = tab.log.rows
        check(entries.size in 1..200)
        check(entries.any { it.decision == "Blocked" && it.site.endsWith("iana.org") &&
            it.kind in listOf("stylesheet","image","script") }) { entries.toString() }
        check(entries.none { it.destination.contains('/') || it.site.contains('/') || it.destination.contains('?') })
        check(entries.zipWithNext().all { (newer,older) -> newer.timeMs >= older.timeMs })
        val blocked = requireNotNull(tab.blocked)
        android.util.Log.i("GribbleCheck","Native log ${entries.size} rows, ${entries.count { it.decision == "Blocked" }} blocked")
        ui { tab.clearLog(entries.first().timeMs+10000) }
        waitForLog()
        check(tab.log.rows.containsAll(entries))
        ui {
            tab.refreshLog()
            tab.clearLog()
            check(tab.log.rows.isEmpty())
        }
        waitForLog()
        ui { tab.refreshLog(); tab.readBlockingCount() }
        waitForLog()
        check(tab.log.rows.isEmpty() && requireNotNull(tab.blocked) >= blocked)
        ui { model.reload() }
        await("reload after clear") { tab.loading }
        await("log navigation") { !tab.loading }
        SystemClock.sleep(600)
        ui { tab.refreshLog() }
        waitForLog()
        check(tab.log.rows.isNotEmpty())
        change { filterLog = false }
        waitForLog()
        check(tab.log.rows.isEmpty())
        change { filterLog = true }
        waitForLog()
        check(tab.log.rows.isEmpty())
        for (value in listOf("example.org/path","example.org?token","example.org:123","user@example.org")) {
            val invalid = org.json.JSONArray().put(org.json.JSONArray().put("").put(value).put(1).put(0).put(0))
            check(runCatching { NativeRequestLog.decode(invalid) }.isFailure)
        }
        for (bad in listOf(list.copy(id="../bad"),list.copy(id=UUID.randomUUID().toString()))) {
            ui { FilterLists.persist(prefs,listOf(bad)) }
            check(runCatching { NativeBlocking.capture(prefs).stage(home) }.isFailure)
        }
    } finally {
        ui { model.endFind(); model.engine.closeTab(tab.id) }
        check(tab.log.rows.isEmpty() && !tab.log.busy)
        list.file(prefs.filterDirectory).delete()
        home.deleteRecursively()
    }
}
