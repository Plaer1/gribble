package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.*
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.LifecycleResumeEffect
import org.gribble.browser.design.Design
import org.gribble.renderercheck.LiveSurface
import org.json.JSONArray
import kotlin.math.roundToInt

/** Values and byte formatting come from LibWebView's TabPerformanceMonitor. */
internal data class GribbleSample(val cpu: Int?, val memory: String, val peak: String,
    val down: String, val up: String, val fps: Int?, val sharing: Int, val history: List<Float>) {
    companion object {
        fun parse(row: JSONArray): GribbleSample {
            val values = row.getJSONArray(8)
            require(values.length() <= 32)
            fun number(i: Int) = row.getDouble(i).takeIf { it.isFinite() && it >= 0 }?.roundToInt()
            fun bytes(i: Int) = row.getString(i).ifEmpty { "—" }
            return GribbleSample(number(1),bytes(2),bytes(3),bytes(4),bytes(5),number(6),row.getInt(7),
                List(values.length()) { values.getDouble(it).toFloat() })
        }
    }
}

@Composable
internal fun GribbleMonitor(surface: LiveSurface) {
    val chrome = Design.chrome()
    var reading by remember(surface) { mutableStateOf<GribbleSample?>(null) }
    LifecycleResumeEffect(surface) {
        val ticket = surface.monitorPerformance { reading = GribbleSample.parse(it) }
        onPauseOrDispose {
            surface.stopMonitoring(ticket)
            reading = null
        }
    }
    val sample = reading
    val shared = (sample?.sharing ?: 0) > 0
    val ink = chrome.accent
    val baseline = chrome.separator
    Column(Modifier.fillMaxWidth().padding(horizontal=12.dp,vertical=4.dp)) {
        Row(Modifier.fillMaxWidth(),verticalAlignment=Alignment.CenterVertically) {
            Row(Modifier.weight(1.2f),verticalAlignment=Alignment.CenterVertically) {
                Canvas(Modifier.width(38.dp).height(16.dp).padding(end=6.dp)) {
                    drawLine(baseline,Offset(0f,size.height),Offset(size.width,size.height),1.dp.toPx())
                    val history = sample?.history.orEmpty()
                    val scale = (history.maxOrNull() ?: 0f).coerceAtLeast(100f)
                    val step = size.width/history.size.coerceAtLeast(20)
                    history.forEachIndexed { i,value ->
                        val x = size.width - (history.size-i-.5f)*step
                        drawLine(ink,Offset(x,size.height),Offset(x,size.height*(1-value/scale)),step*.8f)
                    }
                }
                Text(uiText("CPU ")+(sample?.cpu?.let { "$it%" } ?: "—"),style=Design.Font.caption,color=chrome.text,modifier=Modifier.weight(1f))
            }
            Text(uiText("Mem ")+(sample?.memory ?: "—"),style=Design.Font.caption,color=chrome.text,modifier=Modifier.weight(1.2f))
            Text(uiText("Peak ")+(sample?.peak ?: "—"),style=Design.Font.caption,color=chrome.text,modifier=Modifier.weight(1.2f))
        }
        Row(Modifier.fillMaxWidth()) {
            Text("↓ "+(sample?.let { "${it.down}/s" } ?: "—"),style=Design.Font.caption,color=chrome.text,modifier=Modifier.weight(1.2f))
            Text("↑ "+(sample?.let { "${it.up}/s" } ?: "—"),style=Design.Font.caption,color=chrome.text,modifier=Modifier.weight(1.2f))
            Text(uiText("FPS ")+(sample?.fps ?: "—"),style=Design.Font.caption,color=chrome.text,modifier=Modifier.weight(1.2f))
        }
        if (shared) Text(uiText("CPU and memory include shared processes."),style=Design.Font.caption,color=chrome.muted)
    }
}
