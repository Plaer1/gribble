package org.gribble.browser

import android.os.SystemClock
import org.gribble.browser.data.*
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel

internal fun nativeWebsiteChecks(model: BrowserModel, ui: (() -> Unit) -> Unit, await: (String, () -> Boolean) -> Unit) {
    val settings = model.settings
    val tab = requireNotNull(model.engine.nativeTab)
    val view = requireNotNull(tab.surface)
    fun change(languages: String, privacy: Boolean, policy: String, exception: String) {
        settings.websiteLanguages = languages
        settings.globalPrivacyControl = privacy
        settings.autoplayPolicy = policy
        settings.saveSite("https://example.com",mapOf(MEDIA to exception))
        model.engine.updateViews()
        check(tab.updatingWebsitePreferences)
    }
    fun accepted() {
        await("website preferences") { tab.ready && !tab.updatingWebsitePreferences && !tab.applyingFilters }
        check(view === tab.surface)
    }
    fun checkHeader(query: String, present: Boolean) {
        ui { model.beginFind(); model.pageFind.edit(query) }
        await(query) { model.pageFind.count != null }
        ui {
            val count = model.pageFind.count!!
            model.endFind()
            check(if (present) count > 0 else count == 0) { "$query expected=$present count=$count" }
        }
    }
    fun headers(order: String, privacy: Boolean) {
        val url = "https://httpbingo.org/headers?gribble=${SystemClock.elapsedRealtime()}"
        ui { model.openUrl(url) }
        await("echo") { !tab.loading && tab.url == url }
        SystemClock.sleep(700)
        checkHeader("Accept-Language",true)
        checkHeader(order,true)
        checkHeader("Sec-GPC",privacy)
    }
    ui {
        change("de,en",false,QUIET,PLAY)
        change("fr-CA,fr,en",true,STOP,QUIET)
    }
    accepted()
    var rejected = false
    ui {
        val bad = settings.websitePreferences()
        bad.getJSONObject("autoplay").put("policy","invalid")
        check(view.updateWebsitePreferences(bad.toString().toByteArray()) { rejected = !it })
    }
    await("reject invalid policy") { rejected }
    headers("fr-CA,fr,en",true)
    ui { change("en,fr,fr-CA",false,PLAY,STOP) }
    accepted()
    headers("en,fr,fr-CA",false)
    val unsupported = mutableListOf<String>()
    fun probe(tags: List<String>) {
        var ok: Boolean? = null
        ui {
            val config = settings.websitePreferences().put("languages",org.json.JSONArray(tags))
            check(view.updateWebsitePreferences(config.toString().toByteArray()) { ok = it })
        }
        await("catalog") { ok != null }
        if (ok == true) return
        if (tags.size == 1) unsupported.add(tags.single())
        else {
            probe(tags.take(tags.size/2))
            probe(tags.drop(tags.size/2))
        }
    }
    probe(settings.websiteLanguageCatalog.toList())
    check(unsupported.isEmpty()) { "Unsupported entries: $unsupported" }
    ui { change("",false,QUIET,"ask") }
    accepted()
}
