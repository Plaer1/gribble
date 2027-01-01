package org.gribble.browser.ui.shared

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

/**
 * Phone tabs list — open tabs grouped into stack sections (design §2 Tabs).
 * Shown as a bottom sheet on phone; the tablet uses the tab rail instead.
 *
 * Quiet, no missing info: stacks render first in engine creation order, then
 * unstacked tabs under `stack_unstacked`. With no stacks the list is flat.
 * Tap a tab selects it; the row close button closes it.
 */
@Composable
fun TabsSheet(model: BrowserModel) {
    val newTabLabel = stringResource(R.string.cd_new_tab)
    val doneLabel = stringResource(R.string.done)
    // Read in the composable scope so the list rebuilds when engine snapshots change.
    val stacks = model.stacks
    val tabs = model.tabControls.strip

    Column(modifier = Modifier.fillMaxWidth()) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = Design.Space.lg, vertical = Design.Space.md),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = stringResource(R.string.tabs_title),
                style = Design.Font.comic(20, FontWeight.SemiBold),
                color = Design.chrome().text,
            )
            Spacer(modifier = Modifier.weight(1f))
            CycleButton(model)
            IconButton(
                onClick = { model.newTab(stackId=0) },
                modifier = Modifier
                    .size(Design.Size.hitMin)
                    .semantics { contentDescription = newTabLabel },
            ) {
                Icon(
                    Icons.Filled.Add,
                    contentDescription = null,
                    tint = Design.chrome().icon,
                )
            }
            TextButton(onClick = { model.showTabsSheet = false;model.tabControls.clearSelection() }) {
                Text(doneLabel, style = Design.Font.body, color = Design.chrome().text)
            }
        }
        HorizontalDivider(color = Design.chrome().divider)
        SelectionActions(model)
        LazyColumn(
            modifier = Modifier.fillMaxWidth(),
            contentPadding = PaddingValues(Design.Space.sm),
            verticalArrangement = Arrangement.spacedBy(Design.Space.xs),
        ) {
            tabStackSections(
                stacks = stacks,
                tabs = tabs,
                model = model,
            ) { tab ->
                BrowserTabRow(
                    tab = tab,
                    isSelected = tab.id == model.activeTabId,
                    onSelect = { model.tabControls.tap(tab.id) },
                    onClose = { model.closeTab(tab.id) },
                        model = model,
                )
            }
        }
    }
}
