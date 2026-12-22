package org.gribble.browser

import android.content.Context
import androidx.compose.ui.graphics.Color
import org.gribble.browser.design.contrast
import org.gribble.browser.ui.pages.dashboardInk
import org.gribble.browser.data.*
import org.gribble.browser.engine.SceneAssets
import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONArray
import org.json.JSONObject
import kotlin.math.abs

internal fun backgroundChecks(context: Context) {
    val patterns=JSONArray(SceneAssets.read(context,"patterns.json"))
    check(patterns.length()==19)
    for (base in listOf(Color.White,Color.Black,Color(0xff241634),Color.Gray,Color.Yellow)) {
        for (preferred in listOf(Color.Black,Color.White,Color.Gray)) {
            val ink = dashboardInk(preferred,base)
            check(contrast(ink,base) >= 4.5f)
            if (contrast(preferred,base) >= 4.5f) check(ink == preferred)
        }
    }
    val original="""{"pattern":"dots","enabled":true,"controls":{"rain":{"speedGain":123.456}}}"""
    for (i in 0 until patterns.length()) {
        val key=patterns.getJSONObject(i).getString("key")
        val tuned=patterns.getJSONObject(i).getJSONObject("defaults")
        when (key) {
            "clanker-kene-weave" -> check(tuned.getInt("snakeCount")==8 && tuned.getInt("weaveIntensity")==13)
            "clanker-signal-weave" -> check(tuned.getInt("weaveIntensity")==56 && tuned.getBoolean("pulseWeave"))
            "clanker-emoji-rain","clanker-matrix-rain" -> check(tuned.getDouble("splashRainSpeed")==1.6)
            "clanker-emoji-drift","clanker-gem-drift" -> {
                check(particleBounds(JSONObject(),tuned).start==tuned.getDouble("gemSizeFloor"))
                check(particleBounds(JSONObject().put("gemSizeVariation",90),tuned)==50.0..150.0)
            }
        }
        val scene=JSONObject(previewPattern(original,key))
        check(scene.getString("pattern")==key && scene.getBoolean("enabled")==(key!="none"))
        check(scene.getJSONObject("controls").getJSONObject("rain").getDouble("speedGain")==123.456)
    }
    check(JSONObject(original).getString("pattern")=="dots")
    val draft = JSONObject(original)
    val changes = patternEdit(draft,JSONObject(),"density",70)
    check(!draft.getJSONObject("controls").has("dots"))
    draft.put("controls",changes)
    val published = requireNotNull(websiteScene(draft.toString())).getJSONObject("controls")
    check(published.length()==1 && published.getJSONObject("dots").getInt("density")==70)
    check(patternEdit(draft,JSONObject()).toString()==JSONObject(original).getJSONObject("controls").toString())
    check(draft.getJSONObject("controls").has("dots"))
    check(websiteScene(previewPattern(original,"none"))==null)
    check(websiteScene(draft.put("enabled",false).toString())==null)
    val enabled = websitePatternOptions(AppearancePolicy.defaults,true)
    check(JSONObject(enabled).getJSONObject("theme").getBoolean("useBrowserBackground"))
    val excluded = JSONObject(enabled).put("disabledFor",JSONArray().put("example.org")).toString()
    val detection = websiteDetectionOptions(excluded,true)
    check(JSONObject(detection).getBoolean("detectDarkTheme"))
    val recolor = JSONObject(websiteDetectionOptions(detection,false))
    check(!recolor.getBoolean("detectDarkTheme"))
    check(recolor.getJSONArray("disabledFor").getString(0)=="example.org")
    check(recolor.getJSONObject("theme").getBoolean("useBrowserBackground"))
    val disabled = websitePatternOptions(enabled,false)
    check(!JSONObject(disabled).getJSONObject("theme").getBoolean("useBrowserBackground"))
    val art=JSONObject(SceneAssets.read(context,"sprites.json"))
    check(art.getJSONObject("twemoji").length()==96 && art.getJSONArray("kitchen").length()==96)
    check(art.getJSONObject("twemoji").getString("twemoji/1f355.svg").startsWith("data:image/svg+xml"))
    for (base in listOf(INTENSITY_BASE,SIZE_BASE)) {
        check(abs(base.gain(base)-100)<1e-9)
        for (gain in listOf(0.0,10.87,55.1234,100.0,130.0)) check(abs(gain.rawGain(base).gain(base)-gain)<1e-9)
    }
    val defaults=JSONObject().put("gemSizeVariation",100)
    val values=JSONObject()
    val implicit=particleBounds(values,defaults)
    check(abs(implicit.start-44.44444444)<1e-6 && abs(implicit.endInclusive-155.55555555)<1e-6)
    tuneBackground(values,defaults,"gemSizeCeiling",80.32)
    check(particleBounds(values,defaults)==implicit.start..80.32)
    tuneBackground(values,defaults,"gemSizeFloor",80.32)
    check(particleBounds(values,defaults)==80.32..80.32)
    tuneBackground(values,defaults,"gemSizeVariation",0.0)
    check(particleBounds(values,defaults)==100.0..100.0)
    check(!values.has("gemSizeFloor") && !values.has("gemSizeCeiling"))
    check(particleBounds(JSONObject("""{"gemSizeFloor":300,"gemSizeCeiling":150}"""),defaults)==150.0..150.0)
}

internal fun sceneCatalogCheck(context: Context): String {
    val patterns=JSONArray(SceneAssets.read(context,"patterns.json"))
    val keys=JSONArray(List(patterns.length()) { patterns.getJSONObject(it).getString("key") })
    return """(() => {
        const host=document.createElement("div");
        host.style.cssText="position:fixed;width:300px;height:360px;top:0;left:0";
        const oldTheme=document.documentElement.getAttribute('data-theme');
        document.documentElement.dataset.theme="light";
        host.dataset.theme="dark";
        document.body.append(host);
        let effect;
        try {
            const config={enabled:true,pattern:"none",intensity:0.65,size:2.3,controls:{},lowMotion:true};
            effect=gribbleScene(host,config,null,true);
            for(const key of $keys) {
                effect.updatePreferences({...config,pattern:key});
                if(key==="none") { if(host.childElementCount) return false; }
                else if(key==="dots") {
                    const paint=host.firstElementChild?.style.backgroundImage || "";
                    if(!paint.includes("gradient") || !paint.includes("rgb(98, 199, 232)")) return false;
                }
                else if(!host.querySelector("canvas")?.width) return false;
                if(key==="clanker-starfield") {
                    const pixels=()=>{
                        const canvas=host.querySelector("canvas");
                        return canvas.getContext("2d").getImageData(0,0,canvas.width,canvas.height).data;
                    };
                    const parallel=pixels();
                    if(!parallel.some((v,i)=>i%4===3 && v)) return false;
                    effect.updatePreferences({...config,pattern:key,controls:{[key]:{
                        projection:"perspective",symmetry:"kaleidoscope",headStyle:"emoji",tunnelBackground:"grid"
                    }}});
                    const perspective=pixels();
                    if(!perspective.some((v,i)=>i%4===3 && v && v!==parallel[i])) return false;
                }
            }
            effect.dispose();
            return !host.childElementCount;
        } finally {
            effect?.dispose(); host.remove();
            if(oldTheme===null) document.documentElement.removeAttribute("data-theme");
            else document.documentElement.dataset.theme=oldTheme;
        }
    })()"""
}
