package org.gribble.browser

import android.os.SystemClock
import android.content.res.Configuration
import org.gribble.browser.data.ThemeProfile
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.nativeWebsiteSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.renderercheck.LiveSurface
import org.json.JSONObject
import java.time.LocalTime
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.math.abs

internal val schedulePage = """<!doctype html><title>Waiting</title><body>Native scheme and size
    <script>
    const instance=Math.random().toString(36);
    setInterval(()=>{
        const dark=matchMedia('(prefers-color-scheme: dark)').matches;
        const themed=!!getComputedStyle(document.documentElement).getPropertyValue('--gribble-appearance-text');
        const next=['/scheme',instance,dark,themed,innerWidth].join(' ');
        if(document.title!==next) document.title=next;
    },80);
    </script>""".toByteArray()

internal fun nativeScheduleChecks(prefs: UserSettings, view: LiveSurface, origin: String,
                                  results: LinkedBlockingQueue<String>, ui: (() -> Unit) -> Unit) {
    val seed = prefs.nativeWebsiteSettings()
    val appearance = seed.getJSONObject("appearance").put("interfaceTheme","dark").put("websiteColorScheme","system")
    val options = JSONObject(AppearancePolicy.defaults).put("detectDarkTheme",false)
    val theme = options.getJSONObject("theme").put("styleSystemControls",false)
    val automation = options.getJSONObject("automation").put("enabled",true).put("mode","system").put("behavior","OnOff")
    val zoom = JSONObject()
    seed.getJSONObject("content").put("enableForceDark",true).put("forceDarkOptions",options)
        .put("forceDarkPerHost",JSONObject()).put("defaultZoomLevelFactor",1.0).put("zoomPerHost",zoom)
    fun style() = ui { check(view.applyPageStyle(websiteStyle(seed),true)) }
    var instance: String? = null
    fun expect(label: String, night: Boolean, recolored: Boolean, width: Int? = null): Int {
        val deadline = SystemClock.elapsedRealtime()+6500
        var last = ""
        while (SystemClock.elapsedRealtime() < deadline) {
            val text = results.poll(200,TimeUnit.MILLISECONDS) ?: continue
            if (!text.startsWith("/scheme ")) continue
            last = text
            val parts = text.split(' ')
            if (instance == null) instance = parts[1]
            check(instance == parts[1]) { "Unexpected reload at $label" }
            val actual = parts[4].toInt()
            if (parts[2] == night.toString() && parts[3] == recolored.toString() && actual > 0 &&
                (width == null || abs(width-actual) <= 2)) {
                android.util.Log.i("GribbleCheck","$label dark=$night themed=$recolored width=$actual")
                return actual
            }
        }
        error("$label expected dark=$night themed=$recolored width=$width, last=$last")
    }
    val initial = Configuration(view.resources.configuration)
    val deviceDark = initial.uiMode and Configuration.UI_MODE_NIGHT_MASK == Configuration.UI_MODE_NIGHT_YES
    style()
    ui { view.navigate("$origin/scheme") }
    val width = expect("phone startup",deviceDark,deviceDark)
    val opposite = Configuration(initial)
    opposite.uiMode = (initial.uiMode and Configuration.UI_MODE_NIGHT_MASK.inv()) or
        (if (deviceDark) Configuration.UI_MODE_NIGHT_NO else Configuration.UI_MODE_NIGHT_YES)
    ui { view.dispatchConfigurationChanged(opposite) }
    expect("system changed",!deviceDark,!deviceDark)
    ui { view.dispatchConfigurationChanged(initial) }
    expect("phone restored",deviceDark,deviceDark)
    ui { view.updateEnvironment(true,"UTC") }
    if (!deviceDark) expect("system dark",true,true)
    appearance.put("websiteColorScheme","light")
    style()
    expect("explicit light",false,true)
    theme.put("styleSystemControls",true)
    style()
    expect("native control scheme",true,true)
    theme.put("styleSystemControls",false)
    style()
    expect("explicit light restored",false,true)
    // With light page preferences, only a winning profile styling system controls requests dark.
    val controls = JSONObject(theme.toString()).put("styleSystemControls",true).toString()
    val wide = ThemeProfile(options,false).save("","127.0.0.1",controls)
    val overlap = ThemeProfile(wide,false).save("","other.invalid\n$origin/scheme",theme.toString())
    val content = seed.getJSONObject("content")
    content.put("forceDarkOptions",overlap)
    style()
    expect("domain profile first",true,true)
    content.put("forceDarkOptions",ThemeProfile(overlap,false,1).move(-1))
    style()
    expect("path profile promoted",false,true)
    content.put("forceDarkOptions",options)
    appearance.put("websiteColorScheme","dark")
    ui { view.updateEnvironment(false,"UTC") }
    style()
    expect("explicit dark",true,false)
    val now = LocalTime.now(ZoneOffset.UTC)
    val format = DateTimeFormatter.ofPattern("HH:mm",java.util.Locale.ROOT)
    automation.put("mode","time")
    options.getJSONObject("time").put("activation",now.minusHours(1).format(format))
        .put("deactivation",now.plusHours(1).format(format))
    style()
    expect("UTC window",true,true)
    ui { view.updateEnvironment(false,"Asia/Kolkata") }
    expect("outside UTC window",true,false)
    ui { view.updateEnvironment(false,"UTC") }
    expect("back in UTC window",true,true)
    zoom.put("127.0.0.1",2.0)
    style()
    expect("site zoom",true,true,width/2)
    zoom.remove("127.0.0.1")
    style()
    expect("site reset",true,true,width)
    val scene = appearance.getJSONObject("newTabBackground")
    appearance.put("lowMotion",true)
    theme.put("useBrowserBackground",false)
    scene.put("pattern","clanker-emoji-drift").put("enabled",true).put("baseColor","#321241")
        .put("controls",JSONObject()).put("intensity",0.95)
    style()
    expectNativeDrift(view,true)
    scene.put("enabled",false)
    style()
    expectNativeDrift(view,false)
    scene.put("enabled",true).put("pattern","dots")
    style()
    expectNativeDrift(view,false)
    theme.put("useBrowserBackground",true)
    scene.put("pattern","clanker-starfield")
    style()
    expectNativeDrift(view,true,starfield=true)
    theme.put("useBrowserBackground",false)
    style()
    expectNativeDrift(view,false)
    ui { view.updateEnvironment(false,java.util.TimeZone.getDefault().id) }
    check(view.applyPageStyle(websiteStyle(prefs.nativeWebsiteSettings()),true))
}
