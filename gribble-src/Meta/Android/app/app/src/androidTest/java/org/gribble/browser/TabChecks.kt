package org.gribble.browser

import android.app.Application
import org.gribble.browser.data.withoutTracking
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.pages.searchableSections
import org.json.JSONArray
import org.json.JSONObject

internal fun tabChecks(app: Application) {
    check(withoutTracking("https://a.org?%75tm_x=a&x=+&x=%20#f") == "https://a.org?x=+&x=%20#f")
    for (safe in listOf("https://a.org?utm_x=a&sig=x", "https://a.org#?gclid=y", "https://a.org?%xx&gclid=y"))
        check(withoutTracking(safe) == safe)
    check(searchableSections(emptyList(),false).any { it.match("fps") && it.title=="Display and video" })
    val model=BrowserModel(app)
    val controls=model.tabControls
    val settings=model.settings
    fun fresh(): Int {
        model.newTab("",false,0)
        return model.activeTabId
    }
    try {
        check(searchableSections(emptyList(),false).single { it.match("thumbnail") }.title=="Tab cycler")
        settings.tabPosition="last"
        settings.confirmTabs=false
        settings.keepOpen=true
        settings.relatedOnClose=true
        settings.duplicatePosition="next-to-original"
        settings.newTabMode="dashboard"
        settings.inheritStack=false
        val first=fresh()
        val second=fresh()
        settings.inlineTabAddress=false
        settings.doubleTapTab="rename"
        controls.doubleTap(first)
        check(controls.renaming==first)
        controls.renaming=null
        controls.rename(first,"  Archive  ")
        check(controls.alias(first)=="Archive" && model.tabs.first().title!="Archive")
        controls.rename(first,"a".repeat(257))
        check(controls.alias(first)=="Archive")
        controls.rename(first,"")
        check(controls.alias(first)==null)
        settings.doubleTapTab="ignore"
        controls.doubleTap(first)
        check(controls.renaming==null && model.tabs.size==2)
        settings.inlineTabAddress=true
        controls.doubleTap(second)
        check(controls.editingAddress==second)
        model.selectTab(first)
        controls.submitTabAddress(second,"https://stale.invalid")
        check(controls.editingAddress==null && model.activeTab?.url=="")
        settings.inlineTabAddress=false
        model.duplicateActiveTab()
        val copy=model.activeTabId
        check(model.tabs.map { it.id }==listOf(first,copy,second))
        controls.rename(copy,"Temporary")
        settings.doubleTapTab="close"
        controls.doubleTap(copy)
        check(controls.alias(copy)==null)
        check(model.activeTabId==first)
        settings.tabPosition="after-active"
        val third=fresh()
        check(model.tabs.map { it.id }==listOf(first,third,second))
        settings.afterClose="right-in-tab-order"
        model.closeTab(third)
        check(model.activeTabId==second)
        model.selectTab(first)
        settings.afterClose="left-in-tab-order"
        model.closeTab(fresh())
        check(model.activeTabId==first)
        settings.backgroundLinks=true
        settings.tabPosition="after-related"
        model.openLink("https://related.invalid/related",false,0)
        val child=model.tabs[1].id
        check(model.activeTabId==first && child!=second)
        model.selectTab(child)
        model.closeActiveTab()
        check(model.activeTabId==first)
        val last=fresh()
        model.selectTab(first)
        settings.afterClose="recently-used"
        model.closeTab(first)
        check(model.activeTabId==last)
        settings.activeToPrevious=true
        model.selectTab(second)
        controls.tap(second)
        check(model.activeTabId==last)
        controls.pin(last,true)
        check(controls.strip.first().id==last)
        settings.cycleOrder="recently-used"
        settings.showCycler=true
        controls.begin(true)
        check(controls.highlight==second && model.activeTabId==last)
        controls.end()
        check(model.activeTabId==last)
        controls.begin(true)
        controls.end(controls.highlight)
        check(model.activeTabId==second)
        controls.restore(last,true,System.currentTimeMillis()-40L*86400000L)
        settings.inactiveDays="30"
        check(controls.inactive(last) && !controls.inactive(second))
        settings.multiSelect=true
        settings.includeActive=true
        controls.toggle(last)
        check(controls.selection==setOf(second,last))
        controls.groupSelected()
        val group=model.activeTab!!.stackId
        check(group!=0 && model.tabsInStack(group).size==2)
        val original=model.activeTabId
        val outsider=fresh()
        model.newTab("",false,group)
        val member=model.activeTabId
        check(model.activeTab!!.stackId==group)
        model.selectTab(outsider)
        model.selectTab(member)
        model.closeActiveTab()
        check(model.activeTabId==original)
        model.closeTab(outsider)
        check(model.activeTabId==original)
        settings.confirmTabs=true
        settings.confirmCount="2"
        model.closeStack(group,false)
        check(controls.pending?.ids?.size==2)
        controls.resolveClose(false)
        check(model.tabsInStack(group).size==2)
        model.closeStack(group,false)
        controls.resolveClose(true)
        check(model.tabs.size==1 && model.activeTab!!.url.isEmpty() && controls.pins.isEmpty())
        val dashboard=model.activeTabId
        settings.tabLoadPolicy="after-threshold"
        settings.tabLoadThreshold="1"
        settings.albumCover=true
        val links=listOf("https://related.invalid/one","https://related.invalid/two")
        links.forEach { model.openLink(it,false,0) }
        val deferred=model.tabs.filter { it.id!=dashboard }
        check(deferred.map { it.url }==links)
        check(deferred.all { it.sleeping && model.engine.webViewForTab(it.id)==null })
        controls.begin(false)
        controls.pointAt(deferred.first().id)
        controls.end()
        check(model.activeTabId==dashboard && deferred.all { model.engine.webViewForTab(it.id)==null })
        deferred.forEach { model.closeTab(it.id) }
        settings.tabLoadPolicy="on-open"
        settings.tabLoadThreshold="10"
        settings.albumCover=false
        check(model.engine.newTab("https://restore.invalid/",false,true))
        val sleeping=model.tabs.last().id
        controls.pin(sleeping,true)
        controls.rename(sleeping,"Reading list")
        model.newTab("",false,0)
        model.closeActiveTab()
        check(model.activeTabId==dashboard && model.engine.webViewForTab(sleeping)==null)
        settings.startup="restore"
        check(model.engine.newTab("https://private.invalid/",true,true))
        controls.rename(model.tabs.last().id,"Secret name")
        model.saveSession()
        check(!settings.savedSession.contains("Secret name"))
        val row=JSONArray(settings.savedSession).getJSONObject(0)
        check(row.getBoolean("pinned") && row.getString("url")=="https://restore.invalid/")
        settings.lazyRestore=true
        settings.savedSession=JSONArray().put(row).put(JSONObject().put("url","https://active.invalid/").put("active",true)).toString()
        val restored=BrowserModel(app)
        try {
            restored.start()
            val pin=restored.tabs.first()
            check(restored.tabControls.alias(pin.id)=="Reading list")
            check(pin.id in restored.tabControls.pins && restored.engine.webViewForTab(pin.id)==null)
            check(restored.activeTabId==restored.tabs.last().id)
        } finally { restored.engine.close() }
    } finally { model.engine.close() }
}
