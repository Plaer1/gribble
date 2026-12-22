package org.gribble.browser

import android.content.Context
import org.gribble.browser.data.*
import org.json.JSONObject

internal fun desktopSearchChecks(context: Context) {
    val prefs = UserSettings(context)
    prefs.searchCatalog = "[]"
    prefs.searchEngine = prefs.providers.getValue("DuckDuckGo")
    prefs.privateSearch = prefs.providers.getValue("Brave")
    prefs.lastEngine = prefs.providers.getValue("Google")
    prefs.keepEngine = true
    prefs.addressSearch = true
    prefs.addressSuggestions = true
    prefs.requireNickname = false
    prefs.tabsAlias = "localtabs"
    prefs.tabsShortcut = true
    val fixture = Provider("custom:post","Fixture Search","fixturepost","https://search.invalid/",
        "q={{searchTerms}}\nmode=exact + safe","https://suggest.invalid/?q=%s","phrases",
        image=ImageSearch("https://image.invalid/","file={{imageUrl}}"))
    prefs.saveCatalog(prefs.builtins + fixture)
    prefs.imageEngine = fixture.key
    val data = prefs.desktopSearch()
    check(data.getString("defaultEngineId") == "builtin:duckduckgo")
    check(data.getString("privateEngineId") == "builtin:brave")
    check(data.getString("imageEngineId") == fixture.key)
    data.put("defaultEngineId","builtin:wikipedia").put("tabsShortcutNickname","mytabs")
    prefs.prepareSearchChanges(data)(prefs)
    val saved = UserSettings(context)
    check(saved.lastEngine.isEmpty())
    check(saved.engineRequest("a+b c",false,false) ==
        SearchRequest.Remote("https://en.wikipedia.org/w/index.php?search=a%2Bb%20c",null))
    check(saved.engineRequest("fixture",true,false) == saved.provider(saved.privateSearch).request("fixture"))
    check(saved.completion("fixture",true,true) == null)
    check(saved.engineRequest("@mytabs alpha",false,false) == SearchRequest.Local("tabs","alpha"))
    check(saved.imageProvider() == fixture)
    check(saved.imageProvider()!!.image!!.request("https://example.invalid/image",null).form ==
        "file=https%3A%2F%2Fexample.invalid%2Fimage")
    check(saved.engineRequest("@fixturepost ice + tea",false,false) ==
        SearchRequest.Remote("https://search.invalid/","q=ice+%2B+tea&mode=exact+%2B+safe"))
    val none = saved.desktopSearch().put("defaultEngineId",JSONObject.NULL)
    saved.prepareSearchChanges(none)(saved)
    check(saved.engineRequest("test",false,false) is SearchRequest.Error)
    check(saved.engineRequest("test",false,true) is SearchRequest.Error)
    check(saved.completion("test",false,true) == null)
    check(saved.engineRequest("@wiki test",false,false) is SearchRequest.Remote)
    check(saved.engineRequest("test",true,false) is SearchRequest.Remote)
    val altered = saved.desktopSearch()
    altered.getJSONArray("custom").getJSONObject(0).put("url","http://search.invalid/")
    check(runCatching { saved.prepareSearchChanges(altered) }.isFailure)
    check(runCatching { saved.prepareSearchChanges(saved.desktopSearch().put("tabsShortcutNickname","wiki")) }.isFailure)
    check(saved.imageProvider() == fixture)
    val legacy = fixture.copy(form="q=%s&label=red%2Bblue")
    val restored = legacy.desktopRecord(legacy.key,1).androidProvider(legacy.key)
    check(restored.request("ice tea") == legacy.request("ice tea"))
}
