package org.gribble.browser.ui.shared

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.geometry.Offset
import kotlin.math.*

internal class WebPress(val origin: Offset) {
    var intercepted = false
    var pointer by mutableStateOf<Offset?>(origin)
    var release by mutableStateOf<Offset?>(null)

    fun update(point: Offset) {
        if (pointer != null) pointer = point
    }

    fun finish(point: Offset) {
        if (pointer != null) release = point
        pointer = null
    }

    fun cancel() {
        pointer = null
        release = null
    }
}

internal fun webCenter(origin: Offset, width: Float, height: Float) = Offset(
    origin.x.coerceIn(24f, max(24f, width - 24)),
    origin.y.coerceIn(24f, max(24f, height - 24))
)

// Sample each orbit in dp, keeping only the arcs facing into the viewport.
// Spread sparse actions over the usable arc instead of bunching them at one end.
internal fun webOffsets(count: Int, width: Float, height: Float, diameter: Float, labels: Boolean,
    center: Offset = Offset(width/2, height/2), reverse: Boolean = false): List<Offset>? {
    if (count !in 1..20 || min(width,height) < 48) return null
    val dx = if (labels) 84f else 48f
    val dy = if (labels) 70f else 48f
    fun fits(p: Offset): Boolean {
        val pos = p + center
        return pos.x in dx/2..width-dx/2 && pos.y in 24f..height-dy+24f
    }
    fun clear(a: Offset, b: Offset): Boolean {
        val d = a - b
        return if (labels) abs(d.x) >= dx || abs(d.y) >= dy else d.getDistance() >= 50f
    }
    val points = mutableListOf<Offset>()
    val spacing = ((diameter - 48) / 3.4f).coerceIn(56f, 94f)
    val direction = if (reverse) -1 else 1
    var radius = spacing
    val limit = hypot(width,height)
    while (radius < limit && points.size < count) {
        val ring = mutableListOf<Offset>()
        val samples = ceil(2 * PI * radius / 5).toInt()
        for (i in 0 until samples) {
            val angle = direction * (2 * PI * i / samples - .21 + radius * .007)
            val r = radius + 4 * sin(angle * 3 + radius)
            val p = Offset((r*sin(angle)).toFloat(),(-r*cos(angle)).toFloat())
            if (fits(p) && clear(p,Offset.Zero) && points.all { clear(p,it) } && ring.all { clear(p,it) }) ring.add(p)
        }
        val take = min(count - points.size,ring.size)
        repeat(take) { points.add(ring[it * ring.size / take]) }
        radius += if (ring.isEmpty()) 10f else spacing * .9f
    }
    return if (points.size == count) points + Offset.Zero else null
}

// Same spring equilibrium principle as Qt's advance_spring. Ease the force
// down near the finger so the target stays under it instead of overshooting.
internal fun webPull(delta: Offset): Offset {
    val distance = delta.getDistance()
    val proximity = (1f - distance / 104f).coerceAtLeast(0f)
    return delta * (proximity * min(1f, 24f / max(1f,distance)))
}
