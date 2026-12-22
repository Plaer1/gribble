package org.gribble.browser

import android.app.Application
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.Tile
import org.gribble.browser.model.TileSession
import org.json.JSONArray
import org.json.JSONObject

internal fun tileSessionChecks(app: Application) {
    val tree = Tile.Page(40).split(40,10,true).split(10,70,false).resize("",.3612f).resize("1",.67f)
    val rows=mapOf(10 to 1,70 to 3,40 to 4)
    val ids=mapOf(1 to 101,3 to 108,4 to 120)
    val saved=requireNotNull(TileSession.save(tree,rows,70))
    check(saved.getString("focusedTab")=="3")
    check(saved.getJSONObject("root").getInt("ratio")==3612)
    val decoded=requireNotNull(TileSession.restore(JSONObject(saved.toString()),4,ids,108))
    check(decoded.focus==108 && decoded.tree==Tile.Page(120).split(120,101,true).split(101,108,false)
        .resize("",.3612f).resize("1",.67f))
    check(TileSession.restore(saved,4,ids,120)==null)
    check(TileSession.restore(saved,4,ids-3,-1)?.tree?.ids==listOf(120,101))
    check(TileSession.restore(saved,4,mapOf(1 to 101),-1)?.focus==101)
    check(TileSession.save(tree,mapOf(10 to 1),70)==null)
    fun invalid(change: (JSONObject)->Unit) {
        val copy=JSONObject(saved.toString())
        change(copy)
        check(TileSession.restore(copy,4,ids,-1)==null) { copy }
    }
    invalid { it.put("version",2) }
    invalid { it.put("focusedTab","2") }
    invalid { it.getJSONObject("root").put("ratio",0) }
    invalid { it.getJSONObject("root").put("ratio",5000.5) }
    invalid { it.getJSONObject("root").put("axis","diagonal") }
    invalid { it.getJSONObject("root").getJSONObject("first").put("tab","1") }
    invalid { it.getJSONObject("root").getJSONObject("first").put("tab","06") }
    invalid { it.getJSONObject("root").getJSONObject("first").put("tab","5") }
    var chain: Tile = Tile.Page(1)
    for (id in 2..64) chain=chain.split(1,id,true)
    val full=(1..64).associateWith { it }
    val max=requireNotNull(TileSession.save(chain,full,1))
    check(TileSession.restore(JSONObject(max.toString()),64,full,1)?.tree==chain)
    val tooDeep=chain.split(1,65,true)
    val excess=full+(65 to 65)
    check(TileSession.restore(TileSession.save(tooDeep,excess,1),65,excess,1)==null)

    val model=BrowserModel(app)
    val original=model.settings.savedSession
    val startup=model.settings.startup
    val lazy=model.settings.lazyRestore
    try {
        model.settings.startup="restore"
        model.settings.lazyRestore=true
        fun add(url: String,privateTab: Boolean=false): Int {
            check(model.engine.newTab(url,privateTab,true))
            return model.tabs.last().id
        }
        val hidden=add("https://hidden.invalid/")
        val a=add("https://example.com/")
        val b=add("https://example.com/")
        val secret=add("https://private.invalid/",true)
        model.tabControls.pin(hidden,true)
        model.tabControls.rename(b,"Duplicate")
        model.selectTab(a)
        model.openInSplit(b)
        model.dropTile(secret,b,true,drag=false)
        model.selectTab(secret)
        model.saveSession()
        val text=model.settings.savedSession
        check(!text.contains("private.invalid") && JSONArray(text).length()==3)
        val data=JSONArray(text)
        val layout=data.getJSONObject(0).getJSONObject("tiling")
        check(layout.getString("focusedTab")=="2" && data.getJSONObject(1).getBoolean("active"))
        check(layout.getJSONObject("root").getJSONObject("second").getString("tab")=="3")
        layout.getJSONObject("root").put("ratio",-1)
        model.settings.savedSession=data.toString()
        val restored=BrowserModel(app)
        try {
            restored.start()
            check(restored.tiles==null && restored.tabs.size==3)
            check(restored.activeTabId==restored.tabs[1].id && restored.tabs.first().sleeping)
        } finally { restored.engine.close() }
    } finally {
        model.engine.close()
        model.settings.savedSession=original
        model.settings.startup=startup
        model.settings.lazyRestore=lazy
    }
}
