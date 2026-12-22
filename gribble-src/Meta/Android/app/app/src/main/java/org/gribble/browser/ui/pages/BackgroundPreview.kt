package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.*
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.chromeSafeDrawing
import org.gribble.browser.ui.shared.Backdrop
import org.json.JSONObject
import java.util.Locale
import kotlin.math.round

private fun number(value: Double, places: Int = 4) = "%.${places}f".format(Locale.ROOT,value).trimEnd('0').trimEnd('.')

@Composable
internal fun BackgroundRange(label: String, value: Double, min: Double, max: Double, step: Double,
                             unit: String, base: Double = 100.0, snap: Boolean = false, wrap: Int = 0, live: Boolean = false, change: (Double) -> Unit) {
    var draft by remember(value,min,max) { mutableDoubleStateOf(value.coerceIn(min,max)) }
    var edit by remember { mutableStateOf<String?>(null) }
    Row(verticalAlignment=Alignment.CenterVertically) {
        Text(label,Modifier.weight(1f),style=Design.Font.body,color=Design.chrome().text)
        TextButton(onClick={edit=number(draft.gain(base))}) { Text(number(draft.gain(base),if (base==100.0) 4 else 2)+unit) }
    }
    if (min<max) Slider(draft.toFloat(),onValueChange={
        val raw = if (it==max.toFloat()) max else min + round((it-min)/step)*step
        draft=raw.coerceIn(min,max)
        if (live && draft != value) change(draft)
    },valueRange=min.toFloat()..max.toFloat(),onValueChangeFinished={ if (!live) change(draft) })
    edit?.let { input ->
        val parsed=input.trim().replace(',','.').toDoubleOrNull()?.takeIf { it.isFinite() }
        val adjusted = parsed?.let {
            val snapped = if (snap) kotlin.math.floor(it / step + 0.5) * step else it
            if (wrap > 0) ((snapped % wrap) + wrap) % wrap else snapped
        }
        val valid=adjusted!=null && adjusted in (min.gain(base)-0.000051)..(max.gain(base)+0.000051)
        AlertDialog(onDismissRequest={edit=null},title={Text(label)},text={
            OutlinedTextField(input,{edit=it},singleLine=true,isError=!valid,
                keyboardOptions=KeyboardOptions(keyboardType=KeyboardType.Decimal),
                label={Text("${number(min.gain(base))} – ${number(max.gain(base))}$unit")})
        },confirmButton={TextButton(enabled=valid,onClick={
            if (input!=number(value.gain(base))) change(requireNotNull(adjusted).rawGain(base).coerceIn(min,max))
            edit=null
        }) { Text(uiText("Apply")) }},dismissButton={TextButton(onClick={edit=null}) { Text(uiText("Cancel")) }})
    }
}

@Composable
internal fun BackgroundGains(scene: JSONObject, live: Boolean = false, set: (String,Any) -> Unit) {
    BackgroundRange(uiText("Intensity gain"),scene.getDouble("intensity"),0.0,1.0,0.01,"%",INTENSITY_BASE,live=live) { set("intensity",it) }
    BackgroundRange(uiText("Overall size gain"),scene.getDouble("size"),0.25,3.0,0.05,"%",SIZE_BASE,live=live) { set("size",it) }
}

@Composable
internal fun BackgroundPreview(model: BrowserModel, patterns: List<JSONObject>, initialPattern: String, close: () -> Unit) {
    var json by rememberSaveable {
        val saved = model.settings.background
        mutableStateOf(if (initialPattern.isEmpty()) saved else JSONObject(saved).put("pattern",initialPattern).toString())
    }
    var choosing by remember { mutableStateOf(false) }
    val scene=remember(json) { JSONObject(json) }
    val index=patterns.indexOfFirst { it.getString("key")==scene.getString("pattern") }.coerceAtLeast(0)
    val chrome=Design.chrome()
    var adjust by rememberSaveable { mutableStateOf(false) }
    var tab by rememberSaveable { mutableIntStateOf(0) }
    fun change(name: String, value: Any) { json=JSONObject(json).put(name,value).toString() }
    fun move(by: Int) {
        // Consecutive taps can arrive before the next Compose frame.
        val current = JSONObject(json).getString("pattern")
        val from = patterns.indexOfFirst { it.getString("key")==current }.coerceAtLeast(0)
        val pattern=patterns[(from+by+patterns.size)%patterns.size]
        change("pattern",pattern.getString("key"))
    }
    var inkField by rememberSaveable { mutableStateOf<String?>(null) }
    var trial by remember { mutableStateOf<String?>(null) }
    fun closeInk() { inkField=null; trial=null }
    BackHandler { if (inkField!=null) closeInk() else if (adjust) adjust=false else close() }
    BoxWithConstraints(Modifier.fillMaxSize().imePadding()) {
        val pickerHeight = (maxHeight * .65f).coerceAtLeast(240.dp)
        val editorHeight = (maxHeight * .40f).coerceAtMost(360.dp)
        val field = inkField
        val live = remember(json,field,trial) {
            val draft = if (field!=null && trial!=null) JSONObject(json).put(field,trial).toString() else json
            // Even a disabled draft gets a visible trial. Apply saves only json.
            previewPattern(draft,scene.getString("pattern"))
        }
        Backdrop(model,Modifier.fillMaxSize(),live)
        Spacer(Modifier.fillMaxWidth().windowInsetsTopHeight(WindowInsets.statusBars).background(chrome.toolbar))
        Column(Modifier.align(Alignment.BottomCenter).chromeSafeDrawing().widthIn(max=500.dp).padding(12.dp)) {
            Surface(shape=RoundedCornerShape(22.dp),color=chrome.toolbar.copy(alpha=.96f),contentColor=chrome.text) {
                if (field!=null) {
                    Box(Modifier.heightIn(max=pickerHeight)) {
                        InkEditor(if (field=="baseColor") "Base color" else "Pattern ink",
                            scene.optString(field),InkMode.Background,preview={trial=it},cancel=::closeInk) {
                            change(field,it)
                            closeInk()
                        }
                    }
                } else Column(Modifier.padding(horizontal=12.dp,vertical=6.dp)) {
                    Row(verticalAlignment=Alignment.CenterVertically) {
                        IconButton(onClick={move(-1)}) { Icon(Icons.Default.ChevronLeft,uiText("Previous pattern")) }
                        Box(Modifier.weight(1f)) {
                            Column(Modifier.fillMaxWidth().heightIn(min=48.dp).clickable { choosing=true },
                                horizontalAlignment=Alignment.CenterHorizontally,verticalArrangement=Arrangement.Center) {
                                Row(verticalAlignment=Alignment.CenterVertically) {
                                    Text(uiText(patterns[index].getString("title")),style=Design.Font.title,modifier=Modifier.weight(1f,fill=false))
                                    Icon(Icons.Default.ArrowDropDown,uiText("Choose pattern"))
                                }
                                Note(when {
                                    scene.getString("pattern") == "none" -> uiText("Base color only")
                                    !scene.optBoolean("enabled") -> uiText("Preview only · Off")
                                    else -> uiText("%1 of %2", index+1, patterns.size)
                                })
                            }
                            DropdownMenu(expanded=choosing,onDismissRequest={choosing=false},containerColor=chrome.toolbar) {
                                patterns.forEachIndexed { i,item ->
                                    DropdownMenuItem(text={ Text(uiText(item.getString("title")),color=chrome.text) },
                                        trailingIcon={ if (i==index) Icon(Icons.Default.Check,null,tint=chrome.accent) },
                                        onClick={
                                            change("pattern",item.getString("key"))
                                            choosing=false
                                        })
                                }
                            }
                        }
                        IconButton(onClick={move(1)}) { Icon(Icons.Default.ChevronRight,uiText("Next pattern")) }
                    }
                    Toggle(uiText("Show pattern"),scene.getBoolean("enabled")) { change("enabled",it) }
                    if (adjust) {
                        Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement=Arrangement.spacedBy(8.dp)) {
                            listOf(uiText("Motion"),uiText("Colors"),uiText("Pattern")).forEachIndexed { i,title ->
                                FilterChip(selected=tab==i,onClick={tab=i},label={Text(title)})
                            }
                        }
                        key(index,tab) {
                            Column(Modifier.fillMaxWidth().weight(1f,fill=false).height(editorHeight)
                                .verticalScroll(rememberScrollState()),verticalArrangement=Arrangement.spacedBy(6.dp)) {
                                when (tab) {
                                    0 -> {
                                        BackgroundGains(scene,live=true,set=::change)
                                        Toggle(uiText("Low motion"),scene.optBoolean("lowMotion")) { change("lowMotion",it) }
                                    }
                                    1 -> {
                                        Note(uiText("Automatic follows the browser theme. Tap a color to preview changes."))
                                        InkRow("Base color",scene.optString("baseColor")) { inkField="baseColor" }
                                        InkRow("Pattern ink",scene.optString("color")) { inkField="color" }
                                    }
                                    else -> PatternControls(scene,patterns[index],live=true,save=::change)
                                }
                            }
                        }
                    }
                    Row(Modifier.fillMaxWidth(),horizontalArrangement=Arrangement.SpaceBetween,verticalAlignment=Alignment.CenterVertically) {
                        TextButton(onClick=close) { Text(uiText("Cancel")) }
                        IconButton(onClick={adjust=!adjust}) {
                            Icon(if (adjust) Icons.Default.ExpandMore else Icons.Default.Tune,uiText("Adjust preview"))
                        }
                        Button(onClick={
                            model.settings.background=json
                            model.engine.refreshAppearance()
                            close()
                        }) { Text(uiText("Apply")) }
                    }
                }
            }
        }
    }
}
