package org.gribble.browser

import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import androidx.lifecycle.ViewModelProvider
import org.gribble.browser.data.Provider
import org.gribble.browser.data.UserSettings
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.pages.searchableSections
import org.gribble.browser.ui.pages.ranked
import org.json.JSONArray

internal fun Instrumentation.rendererChoiceChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    prefs.startup = "dashboard"
    prefs.privateSession = false
    prefs.gribbleByDefault = false
    prefs.restoreGribble = false
    prefs.newTabMode = "dashboard"
    prefs.confirmTabs = false
    prefs.lazyRestore = true
    fun launch() = startActivitySync(Intent(app,MainActivity::class.java)
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
    var activity = launch()
    lateinit var model: BrowserModel
    val first = "https://example.com/"
    val second = "https://example.org/"
    fun await(label: String, condition: () -> Boolean) {
        val end = SystemClock.elapsedRealtime()+25000
        while (SystemClock.elapsedRealtime()<end) {
            var ok = false
            ui { ok=condition() }
            if (ok) return
            SystemClock.sleep(120)
        }
        ui { error("$label ${model.tabs} ${model.engine.nativeTab?.problem}") }
    }
    fun bind() {
        ui { model = ViewModelProvider(activity)[BrowserModel::class.java] }
        await("startup") { model.tabs.isNotEmpty() }
    }
    try {
        bind()
        ui {
            check(searchableSections(emptyList(),false).ranked("default renderer").first().title=="Browser engine")
            model.open(org.gribble.browser.model.ChromePage.Settings)
        }
        findVisible("Tabs and startup",true)
        findVisible("New tabs",true)
        findVisible("Gribble · Experimental",true)
        await("choice persisted") { model.gribbleDefault && UserSettings(app).gribbleByDefault }
        findVisible("New tabs")
        SystemClock.sleep(500)
        val image = requireNotNull(uiAutomation.takeScreenshot())
        try {
            app.cacheDir.resolve("renderer-choice.png").outputStream().use {
                image.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
            }
        } finally { image.recycle() }
        ui {
            model.closePage()
            model.newTab()
            check(model.engine.nativeTab?.dashboard==true && model.engine.nativeTab?.surface==null)
            model.settings.newTabMode="blank"
            model.newTab()
            check(model.activeTab?.native==true && model.activeTab?.url=="about:blank")
            model.settings.newTabMode="specific"
            model.settings.newTabAddress=first
            model.newTab()
            check(model.activeTab?.native==true && model.engine.webViewForTab(model.activeTabId)==null)
        }
        await("default renderer") { model.activeTab?.title=="Example Domain" && !model.isLoading }
        ui {
            val id = model.activeTabId
            model.settings.backgroundLinks=true
            model.openLink(second,false,0)
            val background = model.tabs.last()
            check(background.native && background.sleeping && !background.isLoading && model.activeTabId==id)
            check(model.engine.nativeTabs[background.id]?.surface==null)
            model.closeTab(background.id)
            model.settings.gribbleByDefault=false
            model.updatePrivateSession(true)
            model.reopenClosedTab()
            check(model.activeTabId==id && model.canReopenClosedTab)
            model.updatePrivateSession(false)
            model.reopenClosedTab()
            check(model.activeTab?.native==true && model.activeTab?.url==second)
            model.closeActiveTab()
            model.settings.gribbleByDefault=true
            model.newPrivateTab("")
            check(model.activeTab?.isPrivate==true && model.engine.nativeTab?.isPrivate==true && model.engine.webViewForTab(model.activeTabId)==null)
            model.openUrl("https://private.invalid/")
            model.selectTab(id)
            model.openFileHtml("<p>Local</p>","local.html")
            check(model.activeTab?.native==false)
            model.newTab(second,gribble=false)
            val web = model.activeTabId
            model.duplicateActiveTab()
            check(model.activeTab?.native==false)
            model.closeActiveTab()
            model.selectTab(web)
            model.settings.newTabSearch=true
            val provider=Provider("test","Fixture","t","https://example.org/?q=%s")
            val count=model.tabs.size
            val post=provider.copy(url="https://example.org/form",form="q={{searchTerms}}")
            check(!model.submitQuery("invalid",choice=post.copy(url="http://example.org/"),literal=true))
            check(model.tabs.size==count)
            check(model.submitQuery("privateFormMarker",choice=post,literal=true))
            check(model.activeTab?.url==post.url && model.engine.nativeTab?.deferred==true)
            check(!model.engine.load(post.url,model.activeTabId,"a".repeat(4*1024*1024+1)))
            model.settings.startup="restore"
            model.settings.restoreGribble=true
            model.saveSession()
            check(model.settings.savedSession.contains("example.org") && !model.settings.savedSession.contains("privateFormMarker"))
            model.settings.restoreGribble=false
            model.closeActiveTab()
            check(model.submitQuery("search",choice=provider,literal=true))
            check(model.activeTab?.native==true && model.activeTab?.url=="https://example.org/?q=search")
            model.closeActiveTab()
            model.selectTab(id)
            val stack=model.createStack("Native pages",1)
            model.assignTabToStack(id,stack)
            model.settings.startup="restore"
            model.saveSession()
            check(!model.settings.savedSession.contains("example.com"))
            val draft = PhoneControls()
            check(model.mixedEngines && model.activeTab?.engineName == "Gribble")
            check(model.tabs.first { it.id == web }.engineName == "WebView")
            check(draft.stage("phone-control/restoreGribble/true"))
            check(draft.stage("phone-control/restoreGribbleHistory/true"))
            check(draft.stage("phone-control/gribbleByDefault/false"))
            val changes = PhoneControls.prepare(draft.result())
            check(model.gribbleDefault && !model.settings.restoreGribble)
            check(!model.settings.savedSession.contains("example.com"))
            changes(model)
            check(!model.gribbleDefault && model.activeTabId == id && model.activeTab?.native == true)
            check(UserSettings(app).restoreGribble && !UserSettings(app).gribbleByDefault)
            check(UserSettings(app).restoreGribbleHistory)
            val saved=JSONArray(model.settings.savedSession)
            check(saved.length()==2 && !saved.toString().contains("private.invalid")) { saved }
            activity.finish()
        }
        await("activity closed") { activity.isDestroyed }
        activity=launch()
        bind()
        ui {
            check(!model.gribbleDefault && model.settings.restoreGribble)
            check(model.tabs.size==2 && model.activeTab?.native==true && model.activeTab?.url==first)
            check(model.stacks.single().name=="Native pages")
            check(model.tabs.single { !it.native }.url==second)
        }
        await("native restore") { model.activeTab?.title=="Example Domain" && !model.isLoading }
        ui {
            val web=model.tabs.single { !it.native }.id
            val native=model.activeTabId
            model.settings.dragTiles=false
            model.dropTile(web,native,true,drag=false)
            check(model.engine.newTab(second,false,true))
            val duplicate=model.tabs.last().id
            model.tabControls.rename(duplicate,"Another copy")
            model.dropTile(duplicate,web,false,drag=false)
            model.resizeTile("",.4f)
            model.resizeTile("1",.58f)
            model.selectTab(duplicate)
            check(model.engine.newTab("https://deferred.invalid/",false,true))
            model.tabControls.pin(model.tabs.last().id,true)
            check(model.tiledIds==listOf(native,web,duplicate))
            activity.finish()
        }
        await("tiled activity closed") { activity.isDestroyed }
        activity=launch()
        bind()
        await("all visible panes") {
            val native=model.tabs.singleOrNull { it.native } ?: return@await false
            model.tiledIds.size==3 && native.title=="Example Domain" && !native.isLoading &&
                model.engine.nativeTabs[native.id]?.surface?.isShown==true &&
                model.tabs.filter { it.url==second }.let { pages ->
                    pages.size==2 && pages.all { model.engine.webViewForTab(it.id)?.isShown==true && !it.sleeping }
                }
        }
        ui {
            val active=model.activeTabId
            check(model.tabControls.alias(active)=="Another copy" && model.tiledIds.last()==active)
            val hidden=model.tabs.single { it.url=="https://deferred.invalid/" }
            check(hidden.id in model.tabControls.pins && hidden.sleeping && model.engine.webViewForTab(hidden.id)==null)
            val tree=model.tiles as org.gribble.browser.model.Tile.Pairing
            val nested=tree.second as org.gribble.browser.model.Tile.Pairing
            check(tree.vertical && tree.ratio==.4f && !nested.vertical && nested.ratio==.58f)
            check(!model.settings.dragTiles)
        }
        SystemClock.sleep(900)
        val tiles=requireNotNull(uiAutomation.takeScreenshot())
        app.cacheDir.resolve("strip-session.png").outputStream().use {
            tiles.compress(android.graphics.Bitmap.CompressFormat.PNG,100,it)
        }
        tiles.recycle()
        ui {
            model.selectTab(model.tabs.single { it.native }.id)
            val draft = PhoneControls()
            check(draft.stage("phone-control/restoreGribble/false"))
            check(draft.stage("phone-control/gribbleByDefault/true"))
            PhoneControls.prepare(draft.result())(model)
            val persisted = UserSettings(app)
            check(!persisted.restoreGribble && persisted.gribbleByDefault)
            check(!persisted.savedSession.contains("example.com") && persisted.savedSession.contains("example.org"))
            val filtered=JSONArray(persisted.savedSession)
            val layout=filtered.getJSONObject(0).getJSONObject("tiling")
            check(filtered.length()==3 && layout.getJSONObject("root").getString("axis")=="horizontal")
            check(filtered.getJSONObject(layout.getInt("focusedTab")-1).getBoolean("active"))
            val restored = model.activeTabId
            model.newTab("")
            check(model.activeTab?.native == true && model.engine.webViewForTab(model.activeTabId) == null)
            model.closeActiveTab()
            model.selectTab(restored)
        }
    } finally {
        ui { activity.finish() }
        await("teardown") { activity.isDestroyed && app.cacheDir.resolve("native-tabs").listFiles().orEmpty().isEmpty() }
    }
}
