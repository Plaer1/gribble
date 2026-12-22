package org.gribble.browser

import org.gribble.browser.data.nativeWebsiteSettings
import android.app.Application
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.*
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun elementChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val host = "pick.invalid"
    val url = "https://$host/sample"
    val sheet = "document.querySelector('style[data-gribble-elements]')"
    val prefs = UserSettings(app)
    val old = prefs.elementStyles
    val card = ElementRule(ElementMode.Background,"#card")
    val invert = ElementRule(ElementMode.Invert,"#card > div.target")
    check(elementHost(url,true)==null && elementHost("https://x@pick.invalid/",false)==null)
    for (bad in listOf("",".x{color:red}","a,body","a\nb","a".repeat(1025),"#x + script")) {
        check(runCatching { ElementRule(ElementMode.Invert,bad) }.isFailure)
    }
    lateinit var box: GribbleEngineBox
    val ready = CountDownLatch(3)
    val document = """<body style="margin:0"><section id="card"><div class="target" style="height:100vh">
        <svg><svg id="nested"></svg></svg></div></section></body>"""
    fun expect(tab: Int, script: String) {
        repeat(30) {
            val latch = CountDownLatch(1)
            var result = ""
            ui { box.devToolsEval(tab,script) { result=it; latch.countDown() } }
            check(latch.await(10,TimeUnit.SECONDS))
            if (result=="true") return
            Thread.sleep(100)
        }
        val info = CountDownLatch(1)
        var result = ""
        ui { box.devToolsEval(tab,"[location.href,document.querySelector('style[data-gribble-elements]')?.textContent,getComputedStyle(document.querySelector('#card')).borderTop]") { result=it; info.countDown() } }
        info.await(4,TimeUnit.SECONDS)
        error("Tab $tab failed $script with $result")
    }
    ui {
        box=GribbleEngineBox()
        box.bindSettings(prefs)
        box.setJavaScriptEnabled(true)
    }
    try {
        ui {
            prefs.elementStyles="{}"
            prefs.changeRule(host,card,true)
            prefs.changeRule(host,invert,true)
            prefs.changeRule(host,card,true)
            check(UserSettings(app).rulesFor(host)==listOf(card,invert))
            val content = prefs.nativeWebsiteSettings().getJSONObject("content")
            val cards = content.getJSONObject("elementBackgroundSelectorsPerHost").getJSONArray(host)
            val inverted = content.getJSONObject("elementInvertSelectorsPerHost").getJSONArray(host)
            check(cards.length()==1 && cards.getString(0)==card.selector)
            check(inverted.length()==1 && inverted.getString(0)==invert.selector)
            box.onLoadFinished={ _,_ -> ready.countDown() }
            for (id in 1..3) {
                box.newTab(isPrivate=id==3)
                box.webViewForTab(id)!!.layout(0,0,800,1200)
                box.loadHtml(document,id,if (id==2) "https://other.invalid/" else url)
            }
        }
        check(ready.await(45,TimeUnit.SECONDS))
        expect(1,"!!$sheet && getComputedStyle(document.querySelector('#card')).borderTopStyle==='solid'")
        expect(1,"getComputedStyle(document.querySelector('.target')).filter.includes('invert')")
        expect(1,"getComputedStyle(document.querySelector('svg')).filter.includes('invert') && getComputedStyle(document.querySelector('#nested')).filter==='none'")
        for (id in 2..3) expect(id,"!$sheet")
        val picked = CountDownLatch(1)
        var selectors = emptyList<String>()
        ui {
            ElementStyles.hit(box.webViewForTab(1)!!,url,0.5f,0.5f,ElementMode.Background) { path ->
                selectors=path.filter { it.count==1 }.map { it.rule.selector }
                picked.countDown()
            }
        }
        check(picked.await(10,TimeUnit.SECONDS) && selectors==listOf("div.target","#card")) { "Hit returned $selectors" }
        ui {
            ElementStyles.preview(requireNotNull(box.webViewForTab(1)),url,prefs.rulesFor(host),invert)
        }
        expect(1,"getComputedStyle(document.querySelector('.target')).filter==='none' && $sheet.textContent.includes('#card')")
        ui {
            check(prefs.rulesFor(host)==listOf(card,invert))
            ElementStyles.preview(requireNotNull(box.webViewForTab(1)),url,prefs.rulesFor(host),null)
        }
        expect(1,"getComputedStyle(document.querySelector('.target')).filter.includes('invert')")
        ui {
            prefs.changeRule("other.invalid",card,true)
            prefs.resetElementStyles(host)
            check(prefs.rulesFor(host).isEmpty() && prefs.rulesFor("other.invalid")==listOf(card))
            prefs.resetElementStyles("other.invalid")
            box.refreshElementStyles()
        }
        expect(1,"!$sheet && getComputedStyle(document.querySelector('.target')).filter==='none'")
        for (visible in listOf(true,false,true,false)) {
            ui {
                val view = requireNotNull(box.webViewForTab(1))
                ElementStyles.apply(view,url,if (visible) listOf(invert) else emptyList(),true)
            }
            expect(1,"!$sheet && getComputedStyle(document.querySelector('.target')).filter.includes('invert')===$visible")
            check(prefs.rulesFor(host).isEmpty())
        }
    } finally {
        ui { box.close(); prefs.elementStyles=old }
        app.getSharedPreferences("gribble_settings",0).edit().putString("elementStyles",old).commit()
    }
}
