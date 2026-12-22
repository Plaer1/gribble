package org.gribble.browser.ui.shared

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import org.gribble.browser.design.Design

/**
 * Desktop `OpenClankBrandBand` (`UI/Qt/WindowToolbar.cpp`): a 4pt stripe,
 * mostly gold, then the other four accents in 6/6/6/4% tails.
 *
 * Quiet, no missing info: decorative only — not a focusable control.
 */
@Composable
fun OpenClankBrandBand(modifier: Modifier = Modifier) {
    Row(
        modifier = modifier
            .fillMaxWidth()
            .height(Design.Size.brandBandHeight)
            .background(Design.Brand.gold),
    ) {
        BandSegment(0.82f, Design.Brand.gold)
        BandSegment(0.06f, Design.Brand.cyan)
        BandSegment(0.06f, Design.Brand.green)
        BandSegment(0.06f, Design.Brand.coral)
        BandSegment(0.04f, Design.Brand.pink)
    }
}

@Composable
private fun RowScope.BandSegment(weight: Float, color: Color) {
    Box(
        modifier = Modifier
            .weight(weight)
            .fillMaxHeight()
            .background(color),
    )
}
