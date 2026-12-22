package org.gribble.browser

import java.io.File
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit.SECONDS
import org.gribble.browser.data.*
import org.gribble.renderercheck.LiveSurface

internal fun checkClear(view: LiveSurface, storage: Boolean, cache: Boolean, ui: (() -> Unit) -> Unit, since: Long = Long.MIN_VALUE) {
    val replies = LinkedBlockingQueue<Boolean>()
    ui {
        check(!view.clearBrowsingData(false,false) { error("Empty request accepted") })
        check(!view.clearBrowsingData(storage,cache,0L) { error("Zero cutoff accepted") })
        check(view.clearBrowsingData(storage,cache,since) { replies.offer(it) })
        check(!view.clearBrowsingData(storage,cache) { error("Overlapping request accepted") })
    }
    check(replies.poll(12,SECONDS) == true) { "Removal failed for storage=$storage cache=$cache" }
}

// LibHTTP limits each entry to one eighth of the configured cache.
internal fun cacheFixture(path: String) =
    "<!doctype html><!--${"x".repeat(256*1024)}cache-body-$path--><title>$path</title>".toByteArray()

internal fun nativeCacheChecks(home: File, prefs: UserSettings, view: LiveSurface, origin: String,
                              titles: LinkedBlockingQueue<String>, ui: (() -> Unit) -> Unit) {
    val replies = LinkedBlockingQueue<Boolean>()
    fun send(size: Long, valid: Boolean, name: String = CACHE_LIMIT) {
        val config = prefs.websitePreferences()
        config.getJSONObject("configVariables").put(name,size)
        ui { check(view.updateWebsitePreferences(config.toString().toByteArray()) { replies.offer(it) }) }
        check(replies.poll(6,SECONDS) == valid) { "Cache limit $size acceptance" }
    }
    fun load(path: String) {
        ui { view.navigate(origin+path) }
        do {
            val title = titles.poll(10,SECONDS) ?: error("No response for $path")
        } while (title != path)
        Thread.sleep(500)
    }
    val root = home.resolve("XDG_CACHE_HOME")
    fun stored(path: String) = root.walkTopDown().any {
        it.isFile && it.length() in 262144L..1048576L && it.readText().contains("cache-body-$path")
    }
    send(1,true)
    send(0,false)
    send(8,false,"debug.ui.show_advanced_debug_menu")
    load("/cache-small")
    check(!stored("/cache-small")) { "Over-limit response cached" }
    send(8,true)
    load("/cache-large")
    check(stored("/cache-large")) { "Eligible response missing from cache" }
    checkClear(view,true,false,ui)
    check(stored("/cache-large")) { "Site data removal also cleared cache" }
    Thread.sleep(1200)
    val cutoff = System.currentTimeMillis()
    Thread.sleep(1200)
    load("/cache-recent")
    check(stored("/cache-recent"))
    checkClear(view,false,true,ui,cutoff)
    check(stored("/cache-large")) { "Older cached body was evicted" }
    check(!stored("/cache-recent")) { "Recent cached body survived" }
    checkClear(view,false,true,ui)
    check(!stored("/cache-large")) { "Cached body survived removal" }
    send(prefs.diskCacheMiB.toLong(),true)
}
