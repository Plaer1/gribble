package org.gribble.browser

import androidx.webkit.ProfileStore
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import org.gribble.browser.model.BrowserModel
import java.util.UUID

internal fun staleProfiles(mode: String?) {
    check(WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE)) { "No WebView profile support" }
    val store=ProfileStore.getInstance()
    val orphan="gribble-no-history-44f436b4-2ff9-4191-97d1-abf4d2d5a59d"
    val control="gribble-test-isolation-control"
    if (mode=="seed") {
        store.getOrCreateProfile(orphan)
        store.getOrCreateProfile(control)
    } else {
        check(orphan !in store.allProfileNames) { "Orphan was not deleted" }
        if (mode=="verify") {
            check(control in store.allProfileNames) { "Unrelated profile was removed" }
            store.deleteProfile(control)
        }
    }
}

internal fun isolationChecks(model: BrowserModel, ui: (() -> Unit) -> Unit) {
    val site="https://storage-${UUID.randomUUID()}.invalid"
    var regular=-1
    var first=-1
    var second=-1
    val engine=model.engine
    ui {
        check(engine.isolatedSessions)
        model.updateAcceptCookies(true)
        model.updateDomStorage(true)
        model.updateJavaScript(true)
        model.settings.confirmTabs=false
        model.newTab("",false)
        regular=model.activeTabId
    }
    fun read(id: Int, expected: String, write: String?=null) {
        val token=System.nanoTime().toString()
        val set=if (write==null) "" else "document.cookie='fixture=$write; Secure; Path=/';localStorage.setItem('fixture','$write');"
        val html="""<script>
            try {
                $set
                document.title='$token|'+document.cookie+'|'+(localStorage.getItem('fixture')||'');
            } catch(e) {document.title='$token|'+e.name}
            </script>"""
        ui {
            model.selectTab(id)
            check(engine.loadHtml(html,id,"$site/$token"))
        }
        var title=""
        repeat(160) {
            Thread.sleep(80)
            ui { title=engine.webViewForTab(id)?.title.orEmpty() }
            if (title.startsWith("$token|")) {
                val result=title.substringAfter('|')
                val wanted=if (expected.isBlank()) "|" else "fixture=$expected|$expected"
                check(result==wanted) { "Storage tab $id expected $wanted got $result" }
                return
            }
        }
        error("Storage test did not finish: $title")
    }
    read(regular,"regular","regular")
    ui { model.newPrivateTab(""); first=model.activeTabId }
    read(first,"")
    read(first,"session","session")
    ui { model.newPrivateTab(""); second=model.activeTabId }
    read(second,"session")
    read(regular,"regular")
    ui {
        model.closeTab(first)
        model.transientNotes="test note"
    }
    read(second,"session")
    ui {
        model.tabControls.endPrivateSession()
        check(second in model.tabControls.pending!!.ids && regular !in model.tabControls.pending!!.ids)
        model.tabControls.resolveClose(false)
        check(model.tabs.any { it.id==second })
        model.tabControls.endPrivateSession()
        model.tabControls.resolveClose(true)
        check(model.tabs.none { it.isPrivate } && model.transientNotes.isEmpty())
        model.newPrivateTab("")
        first=model.activeTabId
    }
    read(first,"")
    read(regular,"regular")
    read(first,"new","new")
    ui {
        check(WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE))
        val a=WebViewCompat.getProfile(engine.webViewForTab(first)!!)
        val b=WebViewCompat.getProfile(engine.webViewForTab(regular)!!)
        check(a.name!=b.name)
        model.updateAcceptCookies(false)
        check(!a.cookieManager.acceptCookie() && !b.cookieManager.acceptCookie())
        model.updateAcceptCookies(true)
        check(a.cookieManager.acceptCookie() && b.cookieManager.acceptCookie())
        model.updateAcceptThirdPartyCookies(false)
        check(!a.cookieManager.acceptThirdPartyCookies(engine.webViewForTab(first)!!))
        check(!b.cookieManager.acceptThirdPartyCookies(engine.webViewForTab(regular)!!))
        engine.clearBrowsingData(true,true,System.currentTimeMillis()-3600000) { check(it==0) }
    }
    Thread.sleep(500)
    read(first,"new")
    read(regular,"regular")
    ui {
        engine.clearSiteStorage()
        engine.clearCache()
    }
    Thread.sleep(500)
    read(first,"")
    read(regular,"")
    ui {
        check(WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE))
        val previous=WebViewCompat.getProfile(engine.webViewForTab(first)!!).name
        model.closeTab(first)
        android.util.Log.i("GribbleChecks","Profile deletion pending: "+(previous in ProfileStore.getInstance().allProfileNames))
    }
}
