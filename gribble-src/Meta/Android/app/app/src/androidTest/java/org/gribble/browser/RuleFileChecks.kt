package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.net.Uri
import org.gribble.browser.data.*
import org.gribble.browser.engine.GribbleFilter
import org.gribble.browser.ui.pages.RuleFile

internal fun Instrumentation.ruleFileChecks(app: Application, ui: (() -> Unit) -> Unit) {
    check(RuleFile.Filters.read("\uFEFFone\r\ntwo\r".byteInputStream())=="one\ntwo\n")
    check(RuleFile.Hosts.export("x.invalid\na.invalid\nx.invalid")=="a.invalid\nx.invalid\n")
    check(runCatching { RuleFile.Filters.read("a".repeat(65537).byteInputStream()) }.isFailure)
    check(runCatching { RuleFile.Dynamic.read(ByteArray(1048577).inputStream()) }.isFailure)
    check(runCatching { RuleFile.Filters.read(byteArrayOf(-1).inputStream()) }.isFailure)
    val prefs = UserSettings(app)
    val draft = prefs.desktopDraft()
    draft.getJSONObject("contentBlockers").put("enabled",true).put("enableMyFilters",true)
        .put("customFilters","||first.invalid^").put("dynamicRules","")
    val saved = runHubEditor(app,ui,draft,"force-dark","rule-files","about:settings#blocking")
    val apply = prefs.prepareBlockingChanges(saved.getJSONObject("contentBlockers"))
    ui { apply(prefs) }
    check(prefs.filterRules=="||asset.invalid^" && prefs.dynamicRules=="source.invalid dynamic.invalid * block")
    GribbleFilter.configure(prefs)
    fun blocked(host: String) = GribbleFilter.blocked(Uri.parse("https://$host/image.png"),"https://source.invalid/","image","GET",false)
    check(blocked("asset.invalid") && blocked("dynamic.invalid") && !blocked("first.invalid"))
}
