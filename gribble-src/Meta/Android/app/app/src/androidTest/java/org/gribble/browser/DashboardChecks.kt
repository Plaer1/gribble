package org.gribble.browser

import android.app.Activity
import android.view.ViewGroup
import android.webkit.*
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.pages.WeatherView
import org.json.JSONObject
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun dashboardChecks(model: BrowserModel) {
    widgetApplyChecks(model)
    val prefs = model.settings
    prefs.favoriteEntries=""
    prefs.resetDashboard()
    prefs.widgetOrder = "Weather,Weather,removed"
    check(prefs.widgets.size == 6 && prefs.widgets.first() == Widget.Weather)
    prefs.moveWidget(Widget.Notes,Widget.Weather)
    Widget.Notes.resize(prefs)
    val saved = UserSettings(model.getApplication())
    check(saved.widgets.first() == Widget.Notes && !Widget.Notes.full(saved))
    prefs.showWeather=true
    check(!Widget.Weather.visible(prefs,true) && Widget.Weather.visible(prefs,false))
    prefs.favoriteSource="custom"
    prefs.customFavorites="Example | example.com\njavascript:invalid\nhttps://example.com\nhttps://test.invalid"
    check(prefs.favorites(emptyList()) == listOf(Favorite("Example","https://example.com"),Favorite("test.invalid","https://test.invalid")))
    prefs.favoriteSource="folder"
    prefs.favoriteFolder="Recipes"
    check(prefs.favorites(listOf(BookmarkItem(1,"A","https://a.invalid",""),BookmarkItem(2,"B","https://b.invalid","Recipes"))).single().title == "B")
    prefs.newTabMode="specific"
    prefs.newTabAddress="test.invalid"
    check(prefs.newTabTarget()=="https://test.invalid")
    prefs.newTabMode="homepage"
    prefs.homepage="https://home.invalid"
    check(prefs.newTabTarget()==prefs.homepage)
    prefs.homepage=""
    check(prefs.newTabTarget()==null)
    prefs.newTabMode="blank"
    model.newTab(isPrivate=false)
    check(model.activeTab?.url == "about:blank")
    prefs.newTabMode="dashboard"
    check(model.activeTab?.url == "about:blank")
    model.newTab(isPrivate=false)
    check(model.activeTab?.url == "")
    val stack = model.moveTabToNewStack(model.activeTabId)
    val first = model.activeTabId
    model.newTab("",false,stack)
    val second = model.activeTabId
    model.newTab("",true,stack)
    check(model.dashboardStackTab(stack,true)==model.activeTabId)
    check(model.dashboardStackTab(stack,false)==second)
    model.selectTab(first)
    model.newTab("",false,0)
    check(model.dashboardStackTab(stack,false)==first)
    model.closeTab(first)
    check(model.dashboardStackTab(stack,false)==second)
    model.tabs.filter { it.isPrivate }.forEach { model.closeTab(it.id) }
    model.newTab("",true)
    model.transientNotes="Temporary"
    model.closeActiveTab()
    check(model.transientNotes.isEmpty())
    prefs.favoriteEntries=""
    prefs.resetDashboard()
}

internal fun weatherChecks(activity: Activity, ui: (() -> Unit) -> Unit) {
    lateinit var view: WeatherView
    val requests = java.util.concurrent.CopyOnWriteArrayList<String>()
    val denied = java.util.concurrent.CopyOnWriteArrayList<String>()
    var saved = "{}"
    var height = 0
    ui {
        view = WeatherView(activity,"{}",0,0,false,{saved=it},{},{height=it})
        val delegate = view.webViewClient
        view.webViewClient = object : WebViewClient() {
            override fun onPageFinished(v: WebView, url: String) = delegate.onPageFinished(v,url)
            override fun shouldInterceptRequest(v: WebView,r: WebResourceRequest): WebResourceResponse {
                delegate.shouldInterceptRequest(v,r)?.let {
                    denied.add(r.url.toString().take(80))
                    return it
                }
                requests.add(r.url.toString())
                val data = when(r.url.host) {
                    "geocoding-api.open-meteo.com" -> """{"results":[{"name":"Fixture City","latitude":12,"longitude":20}]}"""
                    "api.open-meteo.com" -> """{"current":{"temperature_2m":25,"apparent_temperature":23,"weather_code":0,"wind_speed_10m":10},"daily":{"time":["2026-12-01"],"weather_code":[0],"temperature_2m_min":[19],"temperature_2m_max":[30]}}"""
                    else -> "{}"
                }
                return WebResourceResponse("application/json","utf-8",200,"OK",mapOf("Access-Control-Allow-Origin" to "*"),data.byteInputStream())
            }
        }
        activity.addContentView(view,ViewGroup.LayoutParams(920,800))
        view.show(true)
    }
    fun js(script: String): String {
        val latch = CountDownLatch(1)
        var value = ""
        ui { view.evaluateJavascript(script) { value=it; latch.countDown() } }
        check(latch.await(10,TimeUnit.SECONDS))
        return value
    }
    fun waitFor(script: String) {
        repeat(80) {
            if (js(script) == "true") return
            Thread.sleep(150)
        }
        error("Weather condition $script failed. requests=$requests local=$denied ${js("document.body.innerText")}")
    }
    try {
        waitFor("document.querySelector('form')?.hidden === false")
        check(requests.isEmpty()) { "Early connections $requests" }
        android.util.Log.i("WeatherCheck","Suppressed before search $denied")
        js("document.querySelector('input').value='Fixture';document.querySelector('form').requestSubmit()")
        waitFor("!!document.querySelector('.dashboard-weather-results button')")
        js("document.querySelector('.dashboard-weather-results button').click()")
        waitFor("document.body.innerText.includes('25°C')")
        js("document.querySelector('.dashboard-weather-unit').click()")
        waitFor("document.body.innerText.includes('25°F')")
        ui {
            check(height > 80 && requests.size==3) { "Height $height requests $requests suppressed $denied" }
            check(JSONObject(saved).getString("temperatureUnit")=="fahrenheit")
            check(JSONObject(saved).getJSONObject("location").getString("name")=="Fixture City")
            view.show(false)
        }
        waitFor("document.querySelector('form').hidden")
    } finally {
        ui { (view.parent as? ViewGroup)?.removeView(view);view.release() }
    }
}
