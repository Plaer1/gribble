package org.gribble.browser

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runBlocking
import org.gribble.browser.engine.NativeTab
import org.gribble.browser.engine.TaskSampler
import org.gribble.browser.model.BrowserModel
import java.io.File
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit.SECONDS

internal fun sleepChecks(model: BrowserModel, ui: (() -> Unit) -> Unit, await: (String, () -> Boolean) -> Unit) {
    lateinit var original: NativeTab
    val results = LinkedBlockingQueue<Int>()
    fun discard(expected: Int) {
        ui { model.discardInactive(0) { results.offer(it) } }
        val actual = results.poll(8,SECONDS)
        check(actual == expected) { "Expected $expected releases, got $actual" }
    }
    ui {
        original = requireNotNull(model.engine.nativeTab)
        model.openUrl("https://example.org/")
    }
    await("history") { original.url == "https://example.org/" && original.back && !original.loading }
    fun tasks() = runBlocking(Dispatchers.Main) { TaskSampler().sample(original.surface) }.processes
    val before = tasks()
    val renderers = before.filter { it.name == "Web content" }
    check(renderers.isNotEmpty()) { before }
    discard(0)
    ui {
        model.newTab("",false,gribble=false)
        model.openInSplit(original.id)
    }
    discard(0)
    ui {
        model.closeSplit()
        model.tabControls.pin(original.id,true)
    }
    discard(0)
    ui { model.tabControls.pin(original.id,false) }
    await("hidden") { original.surface?.isAttachedToWindow == false }
    ui { original.requestDiscard({ false }) { results.offer(if (it) 1 else 0) } }
    check(results.poll(8,SECONDS) == 0)
    discard(1)
    await("sleep") { original.sleeping && model.tabs.single { it.id == original.id }.sleeping }
    ui { model.settings.previewMemory=true; model.tabControls.previewing=original.id }
    Thread.sleep(950)
    ui {
        check(original.sleeping && model.activeTabId!=original.id)
        model.tabControls.previewing=null
    }
    await("renderer exit") { renderers.any { !File("/proc/${it.pid}").exists() } }
    val removals = java.util.concurrent.LinkedBlockingQueue<Int>()
    ui { model.engine.clearBrowsingData(true,true,System.currentTimeMillis()-3600000) { removals.offer(it) } }
    check(removals.poll(12,java.util.concurrent.TimeUnit.SECONDS) == 0)
    ui { check(original.sleeping) }
    ui { model.engine.clearBrowsingData(true,true) { removals.offer(it) } }
    check(removals.poll(12,java.util.concurrent.TimeUnit.SECONDS) == 0)
    ui { check(original.sleeping) }
    val after = tasks()
    check(after.any { it.name == "Gribble Hub" && before.any { old -> old.pid == it.pid } }) { after }
    ui {
        check(model.loadedTabCount == model.tabs.count { !it.sleeping })
        model.settings.filterLog = true
        model.engine.updateViews()
    }
    await("settings") { !original.log.busy && !original.log.failed && !original.applyingFilters }
    ui { model.selectTab(original.id) }
    await("wake") { !original.sleeping && !original.loading && original.url == "https://example.org/" && original.back }
    ui { model.goBack() }
    await("back") { !original.loading && original.url == "https://example.com/" && original.forward }
    var interval = ""
    ui {
        interval = model.settings.discardMinutes
        model.newTab("",false,gribble=false)
        model.settings.discardMinutes = "1"
        model.discardInactive(1)
    }
    try {
        Thread.sleep(35000)
        ui { check(!original.sleeping) }
        Thread.sleep(26000)
        await("timed discard") { original.sleeping }
        ui { model.selectTab(original.id) }
        await("timed wake") { !original.sleeping && !original.loading && original.forward }
    } finally {
        ui { model.settings.discardMinutes = interval }
    }
}

internal val sleepFixture = """
    <!doctype html><input autofocus oninput="document.title='/edited '+this.value">
    <script>
    document.title = location.pathname+' '+(sessionStorage.crumb || 'empty')
    sessionStorage.crumb = 'retained'
    </script>
""".trimIndent().toByteArray()

internal class SleepFixtureChecks(
    private val activity: android.app.Activity,
    private val view: org.gribble.renderercheck.LiveSurface,
    private val origin: String,
    private val titles: LinkedBlockingQueue<String>,
    private val ui: (() -> Unit) -> Unit
) {
    private fun expect(title: String) {
        var last: String? = null
        do {
            last = titles.poll(10,SECONDS) ?: error("Expected $title after $last")
        } while (last != title)
        Thread.sleep(350)
    }

    fun checkDiscard(expected: Boolean, clear: Boolean = false) {
        val result = LinkedBlockingQueue<Boolean>()
        ui { activity.setContentView(android.view.View(activity)) }
        Thread.sleep(350)
        ui {
            check(view.requestDiscard(object : org.gribble.renderercheck.LiveSurface.Discard {
                override fun approve() = true
                override fun complete(released: Boolean) { result.offer(released) }
            }))
        }
        val actual = result.poll(8,SECONDS)
        check(actual == expected) { "Expected release=$expected, got $actual" }
        if (clear) checkClear(view,true,false,ui,System.currentTimeMillis()-3600000)
        titles.clear()
        ui { activity.setContentView(view) }
        Thread.sleep(350)
    }

    fun verify() {
        ui { view.navigate("$origin/sleep-one") }
        expect("/sleep-one empty")
        ui { view.navigate("$origin/sleep-two") }
        expect("/sleep-two retained")
        checkDiscard(true)
        expect("/sleep-two retained")
        ui { view.back() }
        expect("/sleep-one retained")
        checkDiscard(true,clear=true)
        expect("/sleep-one empty")
        ui {
            view.onCreateInputConnection(android.view.inputmethod.EditorInfo()).commitText("draft",1)
        }
        expect("/edited draft")
        checkDiscard(false)
    }
}
