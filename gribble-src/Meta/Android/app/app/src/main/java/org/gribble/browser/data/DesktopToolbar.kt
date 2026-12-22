package org.gribble.browser.data

import org.json.JSONObject
import kotlin.math.roundToInt

internal fun UserSettings.writeToolbar(appearance: JSONObject, content: JSONObject) {
    appearance.put("showAllTabsButton",showTabSearch)
        .put("showStatusBar",showProgress)
        .put("showBookmarksBar",bookmarksBar)
        .put("bookmarksBarOnlyOnNewTab",false)
    val saved = JSONObject(siteTextSizes)
    val factors = JSONObject()
    for (host in saved.keys()) factors.put(host,saved.getInt(host)/100.0)
    content.put("defaultZoomLevelFactor",defaultZoom.toInt()/100.0).put("zoomPerHost",factors)
}

internal fun prepareToolbar(appearance: JSONObject, content: JSONObject): UserSettings.() -> Unit {
    val search = appearance.getBoolean("showAllTabsButton")
    val progress = appearance.getBoolean("showStatusBar")
    val bar = appearance.getString("showBookmarksBar")
    require(bar in setOf("always","never","onNewTabPage"))
    fun percent(factor: Double): Int {
        require(factor in 0.5..3.0)
        return (factor*100).roundToInt()
    }
    val defaultSize = percent(content.getDouble("defaultZoomLevelFactor"))
    val factors = content.getJSONObject("zoomPerHost")
    val saved = JSONObject()
    for (host in factors.keys()) {
        require(host.isNotBlank() && host.length <= 255)
        saved.put(host,percent(factors.getDouble(host)))
    }
    return {
        showTabSearch = search
        showProgress = progress
        bookmarksBar = bar
        defaultZoom = defaultSize.toString()
        siteTextSizes = saved.toString()
    }
}
