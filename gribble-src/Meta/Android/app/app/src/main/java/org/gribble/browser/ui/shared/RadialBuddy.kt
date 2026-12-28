package org.gribble.browser.ui.shared

import androidx.compose.animation.core.*
import androidx.compose.foundation.Canvas
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.*
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.*
import java.util.Calendar
import kotlin.math.*

// Same 64-unit artwork and seasonal calendar as UI/Qt/BuddyWidget.cpp.
@Composable
internal fun RadialBuddy(modifier: Modifier, panel: Color, gaze: Offset, motion: Boolean) {
    val winter = remember { Calendar.getInstance().get(Calendar.MONTH) == Calendar.DECEMBER }
    val ink = if (panel.luminance() > .5f) Color(0xff2469d8) else if (winter) Color(0xff8adfff) else Color(0xffffd662)
    val clock = remember { Animatable(0f) }
    LaunchedEffect(motion) {
        if (motion) clock.animateTo(600000f, tween(600000, easing = LinearEasing))
    }
    val pupil by animateOffsetAsState(gaze, spring(.65f, 280f), label = "Buddy gaze")
    val triangle = remember { Path().apply { moveTo(32f,13f); lineTo(53f,50f); lineTo(11f,50f); close() } }
    val eye = remember { Path().apply {
        moveTo(19f,36f); quadraticTo(32f,19.5f,45f,36f); quadraticTo(32f,52.5f,19f,36f); close()
    } }
    val hat = remember { Path().apply {
        moveTo(16f,27f); cubicTo(23f,13f,32f,8f,39f,9f); cubicTo(46f,9f,51f,17f,54f,25f)
        lineTo(49f,27f); quadraticTo(45f,19f,40f,17f); lineTo(42f,28f); close()
    } }
    Canvas(modifier) {
        val ms = if (motion) clock.value else 0f
        val phase = ms % 4000 / 4000
        val lift = sin(phase * 2 * PI).toFloat()
        val breath = sin(ms * 2 * PI / 3700).toFloat()
        scale(size.minDimension / 64f, Offset.Zero) {
            if (winter && motion) repeat(8) { i ->
                val t = (ms / (3500 + (i % 3) * 530) + i * .157f) % 1
                translate(4 + i * 8 + 3 * sin(ms / 1100 + i), 2 + 60 * t) {
                    repeat(3) { axis ->
                        rotate(42 * t + axis * 60, Offset.Zero) {
                            drawLine(Color(0xffe3f8ff),Offset(0f,-2.6f),Offset(0f,2.6f),.9f,
                                alpha = .67f * sin(PI*t).toFloat())
                        }
                    }
                }
            }
            withTransform({
                translate(0f, -(if (lift > 0) 3 else 2) * lift)
                rotate(3 * sin(phase * 2 * PI).toFloat(),Offset(32f,49f))
                scale(1 + .025f * breath,1 - .024f * breath,Offset(32f,35f))
            }) {
                val outline = Stroke(2.9f, join = StrokeJoin.Round)
                drawPath(triangle,panel)
                drawPath(triangle,ink,style=outline)
                drawPath(eye,ink,style=outline)
                drawCircle(ink,6.7f,Offset(32f,36f))
                drawCircle(panel,2.2f,Offset(32f,36f)+pupil)
                if (winter) {
                    drawPath(hat,Color(0xffed434d))
                    drawPath(hat,Color(0xff702831),style=Stroke(1.4f))
                    listOf(Fill, Stroke(1.3f)).forEach { style ->
                        val color = if (style == Fill) Color(0xfffff4dc) else Color(0xff72535a)
                        rotate(-8f,Offset(29f,27f)) {
                            drawRoundRect(color,Offset(14f,23f),Size(30f,8f),CornerRadius(3.5f),style=style)
                        }
                        drawCircle(color,4.6f,Offset(53f,26f),style=style)
                    }
                }
            }
        }
    }
}
