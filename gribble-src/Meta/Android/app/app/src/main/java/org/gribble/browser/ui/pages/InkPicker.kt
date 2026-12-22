package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import android.graphics.Color as AndroidColor
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import org.gribble.browser.design.Design
import org.gribble.browser.design.contrast
import java.util.Locale
import kotlin.math.roundToInt

internal enum class InkMode { Background, Website, Palette }

private val swatches = listOf("#191a1e","#fff4d6","#62c7e8","#a8de53","#ed6ab0","#ff776e","#f6be48")
private val hexDigits = Regex("[a-fA-F0-9]{3}([a-fA-F0-9]{3})?")

internal fun canonicalInk(text: String): String? {
    val digits = text.trim().removePrefix("#").lowercase(Locale.ROOT)
    if (!digits.matches(hexDigits)) return null
    return "#" + if (digits.length==3) digits.map { "$it$it" }.joinToString("") else digits
}

private fun rgb(hex: String) = Color(AndroidColor.parseColor(hex))
private fun hsv(hex: String) = FloatArray(3).also { AndroidColor.colorToHSV(AndroidColor.parseColor(hex),it) }
private fun hex(h: Float, s: Float, v: Float) =
    "#%06x".format(Locale.ROOT,AndroidColor.HSVToColor(floatArrayOf(h,s,v)) and 0xffffff)

@Composable
internal fun InkRow(label: String, color: String, mode: InkMode = InkMode.Background, open: () -> Unit) {
    val chrome = Design.chrome()
    val value = canonicalInk(color)
    val text = value ?: if (mode==InkMode.Website && color.isEmpty()) uiText("Website default") else uiText("Automatic")
    Row(Modifier.fillMaxWidth().heightIn(min=48.dp).clickable(role=Role.Button,onClick=open),
        verticalAlignment=Alignment.CenterVertically) {
        Text(uiText(label),Modifier.weight(1f),color=chrome.text)
        if (value!=null) Spacer(Modifier.size(24.dp).background(rgb(value),CircleShape).border(1.dp,chrome.separator,CircleShape))
        Text("  $text",color=chrome.accent)
    }
}

@Composable
internal fun Ink(label: String, color: String, mode: InkMode = InkMode.Background,
                 companionColor: String? = null, editingText: Boolean = false, save: (String) -> Unit) {
    var open by rememberSaveable(label,color) { mutableStateOf(false) }
    InkRow(label,color,mode) { open=true }
    if (open) Dialog(onDismissRequest={open=false},properties=DialogProperties(usePlatformDefaultWidth=false)) {
        Surface(Modifier.widthIn(max=480.dp).fillMaxWidth().padding(12.dp),
            shape=MaterialTheme.shapes.extraLarge,color=Design.chrome().toolbar,contentColor=Design.chrome().text) {
            InkEditor(label,color,mode,companionColor,editingText,cancel={open=false}) {
                open=false
                if (it!=color) save(it)
            }
        }
    }
}

@Composable
private fun InkChannel(label: String, amount: Float, max: Float, unit: String,
                       stops: List<Color>, change: (Float) -> Unit) {
    val description = "${amount.roundToInt()}$unit"
    Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
        Text(uiText(label),Modifier.width(90.dp),style=MaterialTheme.typography.bodyMedium)
        Box(Modifier.weight(1f),contentAlignment=Alignment.Center) {
            Spacer(Modifier.fillMaxWidth().padding(horizontal=5.dp).height(18.dp)
                .background(Brush.horizontalGradient(stops),CircleShape)
                .border(1.dp,Design.chrome().separator,CircleShape))
            Slider(value=amount,onValueChange=change,valueRange=0f..max,
                modifier=Modifier.semantics { contentDescription=label; stateDescription=description },
                colors=SliderDefaults.colors(activeTrackColor=Color.Transparent,inactiveTrackColor=Color.Transparent,
                    thumbColor=Design.chrome().text))
        }
        Text(description,Modifier.widthIn(min=46.dp).padding(start=6.dp),style=MaterialTheme.typography.labelMedium)
    }
}

@Composable
internal fun InkEditor(label: String, color: String, mode: InkMode,
                       companionColor: String? = null, editingText: Boolean = false,
                       preview: (String) -> Unit = {}, cancel: () -> Unit, apply: (String) -> Unit) {
    val initial = remember(color,label) {
        canonicalInk(color) ?: when {
            mode==InkMode.Website -> "#808080"
            label=="Base color" -> "#f3eedb"
            else -> "#62c7e8"
        }
    }
    val start = remember(initial) { hsv(initial) }
    var h by rememberSaveable { mutableFloatStateOf(start[0]) }
    var s by rememberSaveable { mutableFloatStateOf(start[1]) }
    var v by rememberSaveable { mutableFloatStateOf(start[2]) }
    var input by rememberSaveable { mutableStateOf(initial) }
    // Empty defers to the page on websites and to Gribble's theme for backgrounds.
    var special by rememberSaveable { mutableStateOf(color.takeIf { canonicalInk(it)==null }) }
    fun chosen() = special ?: canonicalInk(input)
    val value = chosen()
    val candidate = rgb(hex(h,s,v))
    fun pick(text: String) {
        special=null
        input=text
        val next = hsv(canonicalInk(text) ?: return)
        if (next[1]>0) h=next[0]
        s=next[1]
        v=next[2]
    }
    fun mix(hue: Float=h, saturation: Float=s, brightness: Float=v) {
        special=null
        h=hue
        s=saturation
        v=brightness
        input=hex(h,s,v)
    }
    LaunchedEffect(value) { if (value!=null) preview(value) }
    Column(Modifier.fillMaxWidth().padding(horizontal=16.dp,vertical=8.dp)) {
        Row(verticalAlignment=Alignment.CenterVertically) {
            Text(uiText(label),Modifier.weight(1f),style=Design.Font.title)
            TextButton(onClick=cancel) { Text(uiText("Cancel")) }
            Button(onClick={chosen()?.let(apply)},enabled=value!=null) { Text(uiText("Apply color")) }
        }
        Column(Modifier.weight(1f,fill=false).verticalScroll(rememberScrollState()),
            verticalArrangement=Arrangement.spacedBy(6.dp)) {
            if (mode!=InkMode.Palette) {
                Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),horizontalArrangement=Arrangement.spacedBy(6.dp)) {
                    if (mode==InkMode.Website)
                        FilterChip(selected=special=="",onClick={special=""},label={Text(uiText("Website default"))})
                    val automatic = if (mode==InkMode.Website) "auto" else ""
                    FilterChip(selected=special==automatic,onClick={special=automatic},label={Text(uiText("Automatic"))})
                    FilterChip(selected=special==null,onClick={special=null},label={Text(uiText("Custom"))})
                }
            }
            if (mode==InkMode.Website) {
                Note(uiText("Website default leaves the page’s colors alone. Automatic uses Gribble’s colors."))
            }
            if (companionColor!=null) {
                val other = rgb(companionColor)
                val background = if (editingText) other else candidate
                val foreground = if (editingText) candidate else other
                Box(Modifier.fillMaxWidth().background(background,MaterialTheme.shapes.medium).padding(12.dp),
                    contentAlignment=Alignment.Center) {
                    Text(uiText("Gribble  Aa  123"),color=foreground,style=MaterialTheme.typography.titleLarge)
                }
                Note(uiText("Contrast ratio  %.2f:1").format(Locale.ROOT,contrast(background,foreground)))
            }
            Row(verticalAlignment=Alignment.CenterVertically,horizontalArrangement=Arrangement.spacedBy(12.dp)) {
                Spacer(Modifier.size(48.dp).background(candidate,CircleShape).border(1.dp,Design.chrome().separator,CircleShape))
                OutlinedTextField(input,::pick,Modifier.weight(1f),singleLine=true,label={Text(if (special==null) uiText("Hex color") else uiText("Custom hex color"))},isError=value==null)
            }
            if (value==null) Text(uiText("Enter 3 or 6 hex digits."),color=MaterialTheme.colorScheme.error)
            InkChannel(uiText("Hue"),h,360f,"°",(0..6).map { Color.hsv(it*60f,1f,1f) }) { mix(hue=it) }
            InkChannel(uiText("Saturation"),s*100f,100f,"%",listOf(Color.hsv(h,0f,v),Color.hsv(h,1f,v))) { mix(saturation=it/100f) }
            InkChannel(uiText("Brightness"),v*100f,100f,"%",listOf(Color.Black,Color.hsv(h,s,1f))) { mix(brightness=it/100f) }
            Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),horizontalArrangement=Arrangement.SpaceEvenly) {
                for (swatch in swatches) Box(Modifier.size(48.dp).clickable(role=Role.Button) { pick(swatch) }
                    .semantics { contentDescription=uiText("Choose %1", swatch) }.padding(6.dp)
                    .background(rgb(swatch),CircleShape).border(if (swatch==value) 3.dp else 1.dp,
                        if (swatch==value) Design.chrome().text else Design.chrome().separator,CircleShape))
            }
        }
    }
}
