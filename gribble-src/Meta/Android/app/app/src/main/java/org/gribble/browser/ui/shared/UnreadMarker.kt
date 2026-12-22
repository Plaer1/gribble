package org.gribble.browser.ui.shared

import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.unit.dp

internal fun Modifier.unreadMarker(style: String?, color: Color): Modifier {
    if (style == null) return this
    return drawWithContent {
        drawContent()
        val inset = 5.dp.toPx()
        val right = size.width - inset
        when (style) {
            "corner" -> drawPath(Path().apply {
                moveTo(right,inset)
                lineTo(right - 10.dp.toPx(),inset)
                lineTo(right,inset + 10.dp.toPx())
                close()
            },color)
            "underline" -> {
                val y = size.height - inset
                drawLine(color,Offset(inset,y),Offset(right,y),2.dp.toPx())
            }
            else -> drawCircle(color,3.5.dp.toPx(),Offset(right - inset,inset + 3.dp.toPx()))
        }
    }
}
