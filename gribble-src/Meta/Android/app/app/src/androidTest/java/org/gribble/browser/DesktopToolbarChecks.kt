package org.gribble.browser

import android.content.Context
import org.gribble.browser.data.*

internal fun desktopToolbarChecks(context: Context) = with(UserSettings(context)) {
    val saved = desktopDraft()
    try {
        defaultZoom = "117"
        siteTextSizes = """{"regular.invalid":126}"""
        privateTextSizes = mapOf("private.invalid" to 144)
        val draft = desktopDraft()
        val content = draft.getJSONObject("content")
        val appearance = draft.getJSONObject("appearance")
        check(!draft.toString().contains("private.invalid"))
        check(content.getDouble("defaultZoomLevelFactor") == 1.17)
        check(content.getJSONObject("zoomPerHost").getDouble("regular.invalid") == 1.26)
        appearance.put("showBookmarksBar","onNewTabPage").put("showAllTabsButton",true).put("showStatusBar",false)
        content.put("defaultZoomLevelFactor",1.25)
        prepareToolbar(appearance,content)(this)
        check(textSize(null,false) == 125 && textSize("regular.invalid",false) == 126)
        check(bookmarksBar == "onNewTabPage" && showTabSearch && !showProgress)
        content.getJSONObject("zoomPerHost").remove("regular.invalid")
        prepareToolbar(appearance,content)(this)
        check(textSize("regular.invalid",false) == 125 && textSize("private.invalid",true) == 144)
        content.put("defaultZoomLevelFactor",4.0)
        check(runCatching { prepareToolbar(appearance,content) }.isFailure)
        check(UserSettings(context).defaultZoom == "125")
    } finally {
        prepareToolbar(saved.getJSONObject("appearance"),saved.getJSONObject("content"))(this)
    }
}
