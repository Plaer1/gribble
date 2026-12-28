package org.gribble.browser

import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.nativeWebsiteSettings
import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.graphics.Color
import android.view.Gravity
import android.widget.*
import org.gribble.browser.engine.SceneAssets
import org.json.JSONArray
import org.json.JSONObject

internal fun websiteStyle(seed: JSONObject): String = JSONObject()
    .put("appearance",seed.getJSONObject("appearance"))
    .put("content",seed.getJSONObject("content")).toString()

// Private host choices travel only on the live style pipe. The startup
// Settings.json and the editor export are built from regular choices alone.
internal fun UserSettings.liveWebsiteStyle(privateTab: Boolean): String {
    val seed = nativeWebsiteSettings(privateTab)
    val style = JSONObject().put("appearance",seed.getJSONObject("appearance"))
        .put("content",seed.getJSONObject("content"))
    if (privateTab) {
        style.put("temporary",JSONObject().put("forceDarkPerHost",JSONObject(privateDarkChoices))
            .put("backgroundOnlyPerHost",JSONObject(privateBackgroundOnly.associateWith { true }))
            .put("zoomPerHost",JSONObject(privateTextSizes.mapValues { it.value/100.0 })))
    }
    return style.toString()
}

// A detached copy for the current Hub. Cancel never changes the active snapshot.
internal class PageStyle(snapshot: String, val host: String) {
    private val root = JSONObject(snapshot)
    val appearance = root.getJSONObject("appearance")
    val scene = appearance.getJSONObject("newTabBackground")
    private val content = root.getJSONObject("content")
    private val overrides = content.getJSONObject("forceDarkPerHost")
    val options = content.getJSONObject("forceDarkOptions")
    val theme = options.getJSONObject("theme")
    val enabled get() = overrides.optBoolean(host,content.getBoolean("enableForceDark"))

    fun dark(enabled: Boolean) {
        content.optJSONObject("backgroundOnlyPerHost")?.remove(host)
        overrides.put(host,enabled)
    }
    fun pattern(key: String) {
        scene.put("pattern",key).put("enabled",key != "none")
        theme.put("useBrowserBackground",key != "none")
        if (key != "none") {
            theme.put("mode",1).put("engine","dynamicTheme")
            dark(true)
        }
    }
    fun snapshot() = root.toString()
}

internal fun Activity.pageStyleDialog(host: String, snapshot: String, initial: String,
                                     applyStyle: (String, Boolean, Int) -> Boolean): Dialog {
    val draft = PageStyle(snapshot,host)
    val palette = JSONArray(SceneAssets.read(this,"patterns.json"))
    val catalog = List(palette.length()) { palette.getJSONObject(it) }
    val names = catalog.map { uiText(it.getString("title")) }.toTypedArray()
    val keys = catalog.map { it.getString("key") }
    fun dp(n: Int) = (resources.displayMetrics.density*n).toInt()
    val cyan = Color.rgb(93,225,233)
    val container = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(20),dp(16),dp(20),dp(12))
        setBackgroundColor(Color.rgb(25,39,42))
    }
    val rows = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    container.addView(ScrollView(this).apply { addView(rows) },LinearLayout.LayoutParams(-1,-2,1f))
    fun label(title: String, size: Float = 14f) = TextView(this).apply {
        text = title
        textSize = size
        setTextColor(if (size >= 16f) cyan else Color.rgb(200,216,218))
        setPadding(0,dp(4),0,dp(4))
        rows.addView(this,-1,-2)
    }
    fun toggle(title: String, value: Boolean, set: (Boolean) -> Unit) = Switch(this).apply {
        text = title
        textSize = 16f
        setTextColor(Color.WHITE)
        switchPadding = dp(12)
        minimumHeight = dp(48)
        isChecked = value
        setOnCheckedChangeListener { _, checked -> set(checked) }
        rows.addView(this,-1,-2)
    }
    label(uiText("Page style"),22f)
    label(uiText("Changes last until you close this preview. Reset restores the entire session’s starting style."))
    val dark = toggle(uiText("Dark Reader for %1", host),draft.enabled,draft::dark)
    label(uiText("Theme for this session"),17f)
    toggle(uiText("Keep websites’ own dark themes"),draft.options.optBoolean("detectDarkTheme")) {
        draft.options.put("detectDarkTheme",it)
    }
    val brightness = label(uiText("Brightness   %1%", draft.theme.getInt("brightness")))
    rows.addView(SeekBar(this).apply {
        max = 200
        progress = draft.theme.getInt("brightness")
        contentDescription = uiText("Brightness")
        setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                draft.theme.put("brightness",value)
                brightness.text = uiText("Brightness   %1%", value)
            }
            override fun onStartTrackingTouch(bar: SeekBar) {}
            override fun onStopTrackingTouch(bar: SeekBar) {}
        })
    },-1,dp(48))
    label(uiText("Website background"),17f)
    var index = if (draft.scene.optBoolean("enabled") && draft.theme.optBoolean("useBrowserBackground"))
        keys.indexOf(draft.scene.optString("pattern")) else keys.indexOf("none")
    var picker: AlertDialog? = null
    rows.addView(Button(this).apply {
        isAllCaps = false
        text = names.getOrNull(index) ?: uiText("Choose pattern")
        setOnClickListener {
            picker = AlertDialog.Builder(this@pageStyleDialog).setTitle(uiText("Background pattern"))
                .setSingleChoiceItems(names,index) { dialog, selected ->
                    index = selected
                    text = names[selected]
                    draft.pattern(keys[selected])
                    dark.isChecked = draft.enabled
                    dialog.dismiss()
                }.show()
        }
    },-1,dp(52))
    toggle(uiText("Low motion"),draft.appearance.optBoolean("lowMotion")) { draft.appearance.put("lowMotion",it) }
    label(uiText("Choosing a pattern turns on Dynamic dark mode. If the site has its own dark theme, turn off “Keep websites’ own dark themes” to see the pattern."))
    val dialog = Dialog(this,android.R.style.Theme_Material_Dialog_NoActionBar)
    dialog.setContentView(container)
    dialog.setOnDismissListener { picker?.dismiss() }
    val actions = LinearLayout(this).apply { gravity = Gravity.END }
    container.addView(actions,-1,-2)
    fun action(name: String, click: () -> Unit) {
        actions.addView(Button(this).apply {
            text = name
            isAllCaps = false
            setTextColor(cyan)
            setBackgroundResource(android.R.drawable.list_selector_background)
            setOnClickListener { click() }
        }, LinearLayout.LayoutParams(0,dp(48),1f))
    }
    fun send(style: String, reset: Boolean = false, mode: Int = 0) {
        if (applyStyle(style,reset,mode)) dialog.dismiss()
        else Toast.makeText(this,uiText("Could not send the style to Gribble."),Toast.LENGTH_SHORT).show()
    }
    label(uiText("Style an element"),17f)
    label(uiText("Apply changes and tap an element on this site. Reset clears temporary picks."))
    val tools = LinearLayout(this)
    rows.addView(tools,-1,-2)
    fun tool(name: String, mode: Int) {
        tools.addView(Button(this).apply {
            text = name
            isAllCaps = false
            setOnClickListener { send(draft.snapshot(),mode = mode) }
        },LinearLayout.LayoutParams(0,dp(56),1f))
    }
    tool(uiText("Background"),2)
    tool(uiText("Invert"),3)
    action(uiText("Reset")) { send(initial,reset = true) }
    action(uiText("Cancel")) { dialog.dismiss() }
    action(uiText("Apply")) { send(draft.snapshot()) }
    dialog.window?.setLayout(minOf(resources.displayMetrics.widthPixels-dp(16),dp(480)),-2)
    return dialog
}
