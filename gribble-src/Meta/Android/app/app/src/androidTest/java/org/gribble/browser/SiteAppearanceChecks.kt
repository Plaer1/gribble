package org.gribble.browser

import android.app.Application
import org.gribble.browser.data.*
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.GribbleEngineBox
import org.json.JSONObject
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun siteAppearanceChecks(app: Application, ui: (() -> Unit) -> Unit) {
    val prefs = UserSettings(app)
    val host = "theme.invalid"
    val url = "https://$host/read?topic=private"
    val other = "https://next.invalid/"
    val page = "<html><body><p>Theme sample</p></body></html>"
    lateinit var box: GribbleEngineBox
    val loaded = CountDownLatch(3)
    fun size(id: Int) = box.webViewForTab(id)!!.settings.textZoom
    fun engineIs(id: Int, expected: String) {
        var value = ""
        repeat(60) {
            val ready = CountDownLatch(1)
            ui { box.devToolsEval(id,"document.documentElement.dataset.gribbleEngine || ''") {
                value=it
                ready.countDown()
            } }
            check(ready.await(12,TimeUnit.SECONDS))
            if (value == JSONObject.quote(expected)) return
            Thread.sleep(125)
        }
        error("Tab $id expected $expected, observed $value")
    }
    ui {
        prefs.defaultZoom="110"
        prefs.siteTextSizes="{}"
        prefs.darkEnabled=false
        prefs.darkOverrides="{}"
        prefs.darkOptions=JSONObject(AppearancePolicy.defaults).apply {
            getJSONObject("theme").put("engine","cssFilter")
        }.toString()
        prefs.setTextSize(host,false,130)
        prefs.setDarkChoice(host,false,true)
        box=GribbleEngineBox()
        box.bindSettings(prefs)
        box.setJavaScriptEnabled(true)
        box.onLoadFinished={ _,_ -> loaded.countDown() }
    }
    try {
        ui {
            for (id in 1..3) {
                box.newTab(isPrivate=id>1)
                box.loadHtml(page,id,if (id==3) other else url)
            }
        }
        check(loaded.await(60,TimeUnit.SECONDS))
        engineIs(1,"cssFilter")
        engineIs(2,"cssFilter")
        ui {
            check(size(1)==130 && size(2)==130 && size(3)==110)
            prefs.setDarkChoice(host,true,false)
            prefs.setDarkChoice("next.invalid",true,true)
            prefs.setTextSize(host,true,175)
            prefs.defaultZoom="105"
            box.refreshTextSizes()
            box.refreshAppearance()
            check(size(1)==130 && size(2)==175 && size(3)==105)
        }
        engineIs(2,"")
        engineIs(1,"cssFilter")
        engineIs(3,"cssFilter")
        ui {
            prefs.setDarkChoice(host,true,false,backgroundOnly=true)
            box.refreshAppearance()
        }
        engineIs(2,"backgroundOnly")
        engineIs(1,"cssFilter")
        check(!UserSettings(app).backgroundOnly(host,true))
        ui {
            prefs.setDarkChoice(host,true,false)
            box.refreshAppearance()
        }
        engineIs(2,"")
        val restored = UserSettings(app)
        check(restored.textSize(host,true)==130 && restored.darkChoice(host,true)==true)
        check(!AppearancePolicy.evaluate(app,prefs,url,true).getBoolean("enabled"))
        val file = exportDarkOptions(prefs.darkOptions,prefs.darkEnabled,prefs.darkOverrides)
        check("next.invalid" !in file && "topic" !in file)
        val navigate=CountDownLatch(1)
        ui {
            prefs.setTextSize(host,true,null)
            prefs.setDarkChoice(host,true,null)
            box.refreshTextSizes()
            box.refreshAppearance()
            check(size(2)==130)
            box.onLoadFinished={ id,_ -> if (id==1) navigate.countDown() }
            box.loadHtml(page,1,other)
        }
        check(navigate.await(45,TimeUnit.SECONDS))
        engineIs(2,"cssFilter")
        engineIs(1,"")
        ui {
            check(size(1)==105)
            prefs.setTextSize(host,true,180)
            box.closeTab(2)
            check(prefs.textSize(host,true)==180 && prefs.darkChoice("next.invalid",true)==true)
            box.closeTab(3)
            check(prefs.privateTextSizes.isEmpty() && prefs.privateDarkChoices.isEmpty())
            check(prefs.textSize(host,true)==130 && prefs.darkChoice("next.invalid",true)==null)
            prefs.setTextSize(host,false,null)
            check(prefs.textSize(host,false)==105)
        }
    } finally {
        ui { box.close() }
    }
}
