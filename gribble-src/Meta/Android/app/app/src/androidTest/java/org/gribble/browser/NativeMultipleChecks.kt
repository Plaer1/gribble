package org.gribble.browser

import android.app.Application
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runBlocking
import org.gribble.browser.engine.NativeTab
import org.gribble.browser.engine.TaskSampler
import org.gribble.browser.model.BrowserModel

internal fun multipleChecks(app: Application, model: BrowserModel, ui: (() -> Unit) -> Unit,
                            await: (String, () -> Boolean) -> Unit) {
    val root = app.cacheDir.resolve("native-tabs")
    val home = root.listFiles()!!.single()
    lateinit var original: NativeTab
    lateinit var copy: NativeTab
    ui {
        original = requireNotNull(model.engine.nativeTab)
        model.duplicateActiveTab()
        copy = requireNotNull(model.engine.nativeTab)
        check(copy !== original && copy.url == original.url)
        check(model.engine.nativeTabs.keys.all { model.engine.webViewForTab(it) == null })
    }
    await("second Hub") { copy.ready && !copy.loading && copy.title == "Example Domain" }
    check(home.exists() && root.listFiles()!!.size == 2)
    runBlocking(Dispatchers.Main) {
        val surfaces = model.engine.nativeTabs.values.map { requireNotNull(it.surface) }
        val report = TaskSampler().sampleAll(surfaces)
        check(!report.unavailable && report.processes.count { it.name == "Gribble Hub" } == 2) { report }
        check(report.processes.count { it.name == "Android browser" } == 1)
        check(model.loadedTabCount == model.tabs.count { !it.sleeping })
        model.settings.tabAudioPolicy = "only-active"
        model.engine.audio.refresh()
        check(original.muted && !copy.muted)
        model.settings.filterLog = true
        model.engine.updateViews()
    }
    await("both policies") { listOf(original,copy).all { !it.log.busy && !it.log.failed && !it.applyingFilters } }
    ui { org.gribble.browser.engine.GribbleEngineBox().use { it.clearCache() } }
    val tabIds = model.tabs.map { it.id }
    val removals = java.util.concurrent.LinkedBlockingQueue<Int>()
    ui { model.engine.clearBrowsingData(true,true) { removals.offer(it) } }
    check(removals.poll(12,java.util.concurrent.TimeUnit.SECONDS) == 0)
    ui { check(model.tabs.map { it.id } == tabIds) }
    ui { model.openUrl("https://example.org/") }
    await("copy history") { copy.url == "https://example.org/" && copy.back && !copy.loading }
    ui {
        model.selectTab(original.id)
        check(!original.muted && copy.muted)
        check(model.activeTab?.url == "https://example.com/" && !model.canGoBack)
        check(model.engine.closeTab(copy.id))
    }
    await("one profile") { root.listFiles()?.singleOrNull() == home }
    ui { model.openUrl("https://example.org/") }
    await("survivor") { original.url == "https://example.org/" && original.back && !original.loading }
    ui {
        model.goBack()
    }
    await("survivor back") { original.url == "https://example.com/" && !original.loading }
    ui { check(model.engine.closeTab(original.id)) }
    await("both profiles removed") { root.listFiles().orEmpty().isEmpty() }
}
