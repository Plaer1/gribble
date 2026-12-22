package org.gribble.browser

import android.app.Application
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.model.ChromePage
import org.gribble.browser.ui.pages.searchableSections
import org.json.JSONArray

internal fun searchChecks(app: Application) {
    val model=BrowserModel(app)
    val prefs=model.settings
    val store=app.getSharedPreferences("gribble_library",0)
    val original=store.getString("bookmarks",null)
    try {
        val index=searchableSections(emptyList(),false)
        check(index.single { it.match("autocomplete") }.title=="Suggestions")
        check(index.single { it.match("separate toolbar") }.title=="Search field")
        check(prefs.builtins.filter { it.suggest.isNotEmpty() }.map { it.nickname } ==
            listOf("brave","ddg","google","kagi","yandex"))
        prefs.searchEngine=prefs.providers.getValue("DuckDuckGo")
        prefs.privateSearch=prefs.providers.getValue("Wikipedia")
        prefs.addressSearch=true
        prefs.keepEngine=true
        prefs.lastEngine=""
        prefs.addressSuggestions=false
        prefs.fieldSuggestions=false
        prefs.requireNickname=false
        check(prefs.completion("coffee",false,true)==null && prefs.completion("coffee",false,false)==null)
        prefs.addressSuggestions=true
        check(prefs.completion("a+b c",false,true)?.address=="https://duckduckgo.com/ac/?q=a%2Bb%20c")
        check(prefs.completion("coffee",false,false)==null)
        prefs.fieldSuggestions=true
        for (q in listOf("@history sensitive","@tabs sensitive","@bookmarks sensitive","@unknown sensitive",
            "about:settings","https://example.com/secret","example.com","me@example.com","@wiki unsupported",
            "@ddg https://example.com/","@ddg ","file:///test","password@example.com")) {
            check(prefs.completion(q,false,true)==null) { q }
            check(prefs.completion(q,false,false)==null) { q }
        }
        prefs.requireNickname=true
        check(prefs.completion("coffee",false,true)==null)
        check(prefs.completion("@google coffee",false,true)?.engine?.name=="Google")
        check(prefs.completion("@google coffee",true,true)==null)
        check(prefs.engineRequest("@history fixture",true,false) is SearchRequest.Error)
        val provider=Provider("custom:fixture","Test","fixture","https://search.invalid/?q=%s",
            suggest="https://suggest.invalid/?text=%s")
        provider.validate()
        check(runCatching { provider.copy(suggest="https://%s.invalid/").validate() }.isFailure)
        check(runCatching { provider.copy(suggest="http://example.invalid/%s").validate() }.isFailure)
        prefs.searchCatalog=JSONArray().put(provider.json()).toString()
        check(UserSettings(app).completion("@fixture iced tea",false,false)?.address=="https://suggest.invalid/?text=iced%20tea")
        val raw=provider.copy(url="https://search.invalid/?raw=%S&encoded=%s")
        raw.validate()
        check(raw.request("a+b").address.endsWith("raw=a+b&encoded=a%2Bb"))
        val post=provider.copy(url="https://search.invalid/",form="q={{searchTerms}}\nlabel=a & b")
        post.validate()
        check(post.request("tea + ice").form=="q=tea+%2B+ice&label=a+%26+b")
        val other=post.copy(key="custom:additional",name="Other",nickname="extra",enabled=false,
            image=ImageSearch("https://images.invalid/?q={{imageUrl}}"))
        prefs.saveCatalog(prefs.builtins)
        check(org.json.JSONObject(prefs.customSearchBackup().decodeToString()).getJSONArray("engines").length()==0)
        prefs.saveCatalog(prefs.builtins+listOf(provider,other))
        val file=org.json.JSONObject(prefs.customSearchBackup().decodeToString())
        val records=file.getJSONArray("engines")
        check(file.getInt("version")==1 && file.length()==2 && records.length()==2)
        val firstEngine=records.getJSONObject(0)
        val secondEngine=records.getJSONObject(1)
        check(!firstEngine.getBoolean("builtin") && firstEngine.getBoolean("supportsSuggestions"))
        check(firstEngine.getJSONArray("parameters").length()==0 && !firstEngine.getBoolean("supportsImageSearch"))
        check(firstEngine.getInt("order")==0 && secondEngine.getInt("order")==1 && !secondEngine.getBoolean("enabled"))
        check(secondEngine.getJSONObject("imageSearch").getJSONArray("parameters").length()==0)
        check(secondEngine.androidProvider(other.key)==other)
        prefs.saveCatalog(prefs.builtins+provider)
        val ddg=prefs.provider(prefs.searchEngine)
        prefs.lastEngine=ddg.key
        prefs.privateSearch=ddg.key
        val hidden=ddg.copy(enabled=false,nickname="hidden")
        val rows=prefs.catalogProviders().map { if (it==ddg) hidden else it }
        prefs.saveCatalog(rows)
        val fresh=UserSettings(app)
        check(hidden in fresh.catalogProviders() && hidden !in fresh.allProviders())
        check(fresh.searchProvider(false)!=ddg && fresh.privateSearch.isEmpty() && fresh.lastEngine.isEmpty())
        check(fresh.engineRequest("@hidden tea",false,true) is SearchRequest.Error)
        check(runCatching { prefs.saveCatalog(rows.map { it.copy(enabled=false) }) }.isFailure)
        check(runCatching { prefs.saveCatalog(rows+provider.copy(key="2",name="Other",nickname="hidden")) }.isFailure)
        val second=provider.copy(key="2",name="Other",nickname="other")
        prefs.saveCatalog(prefs.builtins+second+provider)
        check(UserSettings(app).catalogProviders().takeLast(2)==listOf(second,provider))
        prefs.saveCatalog(prefs.builtins+provider)
        check(UserSettings(app).provider(ddg.key)==ddg)
        prefs.searchEngine=ddg.key
        prefs.privateSearch=prefs.providers.getValue("Wikipedia")
        check(Suggestions.parse("""["te",["tea","TEA","test",null,1,{}]]""".toByteArray(),"opensearch")==listOf("tea","test"))
        check(Suggestions.parse("""[{"phrase":"tea"},{"phrase":"test"}]""".toByteArray(),"phrases")==listOf("tea","test"))
        check(Suggestions.parse(ByteArray(65537),"opensearch").isEmpty())
        check(Suggestions.parse("<html>".toByteArray(),"opensearch").isEmpty())
        prefs.confirmTabs=false
        prefs.bookmarkAlias="bookmarks"
        prefs.bookmarkShortcut=true
        prefs.tabsAlias="tabs"
        prefs.tabsShortcut=true
        prefs.historyAlias="history"
        prefs.historyShortcut=true
        prefs.directSites=true
        prefs.homepage="mistyped launch text"
        model.goHome()
        check(model.activeTab?.url.isNullOrEmpty() && model.tabs.isNotEmpty())
        check(dashboardAddress("example.invalid/path")=="https://example.invalid/path")
        model.newTab("",false)
        val first=model.activeTabId
        model.library.addBookmark("Tea fixture","https://book.invalid/")
        model.library.addHistory("Tea fixture","https://history.invalid/")
        check(model.localMatches("Tea fixture",true).first().url=="https://book.invalid/")
        prefs.directSites=false
        check(model.localMatches("Tea fixture",true).isEmpty())
        check(model.localMatches("@bookmarks Tea fixture",false).isNotEmpty())
        check(model.localMatches("@history Tea fixture",false).isNotEmpty())
        model.newTab("",true)
        check(model.localMatches("@history Tea fixture",true).isEmpty())
        check(model.localMatches("@tabs ",true).none { it.tab==first })
        model.newTab("",false)
        check(model.localMatches("@tabs ",true).any { it.tab==first })
        check(model.submitQuery("@tabs tea") && model.openPage==ChromePage.TabSearch)
        model.closePage()
        prefs.retainQuery=true
        prefs.newTabSearch=true
        val count=model.tabs.size
        check(model.submitQuery("@fixture hibiscus tea"))
        check(model.tabs.size==count+1 && model.activeTab?.url=="https://search.invalid/?q=hibiscus%20tea")
        check(prefs.searchProvider(false)==provider && prefs.searchProvider(true).nickname=="wiki")
        check(model.retainedSearch=="@fixture hibiscus tea")
        prefs.newTabSearch=false
        check(model.submitQuery("@tabs secret",choice=provider,literal=true))
        check(model.activeTab?.url=="https://search.invalid/?q=%40tabs%20secret")
        model.addressFieldText="discard draft"
        model.addressFocus(false)
        check(model.addressFieldText==model.activeTab?.url)
    } finally {
        model.engine.close()
        store.edit().putString("bookmarks",original).commit()
        prefs.newTabSearch=false
        prefs.addressSuggestions=false
        prefs.fieldSuggestions=false
    }
}
