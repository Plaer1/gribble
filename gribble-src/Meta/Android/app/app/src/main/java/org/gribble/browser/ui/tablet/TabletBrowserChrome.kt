package org.gribble.browser.ui.tablet

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import org.gribble.browser.ui.shared.addressKeys
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.ArrowForward
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Public
import androidx.compose.material.icons.filled.HistoryToggleOff
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import org.gribble.browser.ui.shared.addressFocus
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.LoadProgressBar
import org.gribble.browser.ui.PageViewport
import org.gribble.browser.ui.shared.HorizontalTabs
import org.gribble.browser.ui.shared.TabsSheet
import org.gribble.browser.ui.shared.BrowserTabRow
import org.gribble.browser.ui.shared.tabWheel
import org.gribble.browser.ui.shared.OpenClankBrandBand
import org.gribble.browser.ui.shared.OverflowMenu
import org.gribble.browser.ui.shared.tabStackSections

/**
 * Tablet chrome defaults to tabs above the bottom toolbar. Side rails remain optional.
 * Spec: `UI/Mobile/Design/MobileDesign.md` §3 Tablet, §5 Color.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun TabletBrowserChrome(model: BrowserModel, contentPadding: Modifier = Modifier) {
    val chrome = Design.chrome()
    val position = model.settings.wideTabs
    val unified = position == "unified"
    Row(modifier = Modifier.fillMaxSize().background(chrome.toolbar).then(contentPadding).imePadding()) {
        if (position=="left" || unified) {
            TabRail(model,Modifier.width(Design.Size.tabRailMax).fillMaxHeight())
            Box(Modifier.fillMaxHeight().width(1.dp).background(chrome.divider))
        }
        Column(
            modifier = Modifier
                .weight(1f)
                .fillMaxHeight(),
        ) {
            if (position=="top") HorizontalTabs(model,true)
            if (position!="bottom") {
                if (model.isFinding) org.gribble.browser.ui.shared.FindBar(model)
                else if (!unified) TabletTopBar(model)
            }
            Column(Modifier.weight(1f).fillMaxWidth()) {
                if (!model.isFinding && !unified) org.gribble.browser.ui.shared.SearchTools(model)
                org.gribble.browser.ui.shared.BookmarksBar(model)
                org.gribble.browser.ui.shared.DiagnosticsBar(model)
                if (model.settings.showBand) OpenClankBrandBand()
                if (model.settings.showProgress) LoadProgressBar(model = model)
                Box(modifier = Modifier.weight(1f).fillMaxWidth()) {
                    PageViewport(model = model)
                }
                if (position=="bottom") HorizontalTabs(model,true)
            }
            if (position=="bottom") {
                if (model.isFinding) org.gribble.browser.ui.shared.FindBar(model)
                else TabletTopBar(model)
            }
        }
        if (position=="right") {
            Box(Modifier.fillMaxHeight().width(1.dp).background(chrome.divider))
            TabRail(model,Modifier.width(Design.Size.tabRailMax).fillMaxHeight())
        }
    }

    if (model.showTabsSheet) {
        ModalBottomSheet(onDismissRequest = { model.showTabsSheet=false; model.tabControls.clearSelection() },
            containerColor=chrome.sheet, contentColor=chrome.text) { TabsSheet(model) }
    }
    if (model.showMenu) {
        ModalBottomSheet(
            onDismissRequest = { model.showMenu = false },
            containerColor = chrome.toolbar,
            contentColor = chrome.text,
        ) {
            OverflowMenu(model = model)
        }
    }
}

@Composable
private fun TabRail(model: BrowserModel, modifier: Modifier = Modifier) {
    val chrome = Design.chrome()
    val tabsLabel = stringResource(R.string.cd_tabs)
    val newTabLabel = stringResource(R.string.cd_new_tab)
    // Read in the composable scope so the list rebuilds when engine snapshots change.
    val stacks = model.stacks
    val tabs = model.tabControls.strip

    Surface(
        modifier = modifier,
        color = chrome.sidebar,
    ) {
        Column {
            if (model.settings.wideTabs=="unified") {
                TabletTopBar(model,unified=true)
                org.gribble.browser.ui.shared.SearchTools(model)
            }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(Design.Size.toolbarHeight)
                    .padding(horizontal = Design.Space.md),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = stringResource(R.string.tabs_title),
                    style = Design.Font.comic(18, FontWeight.SemiBold),
                    color = chrome.text,
                    modifier = Modifier.semantics { contentDescription = tabsLabel },
                )
                Spacer(modifier = Modifier.weight(1f))
                org.gribble.browser.ui.shared.CycleButton(model)
                IconButton(
                    onClick = { model.newTab(stackId=0) },
                    modifier = Modifier
                        .size(Design.Size.hitMin)
                        .semantics { contentDescription = newTabLabel },
                ) {
                    Icon(
                        Icons.Filled.Add,
                        contentDescription = null,
                        tint = chrome.icon,
                    )
                }
            }
            HorizontalDivider(color = chrome.separator)
            org.gribble.browser.ui.shared.SelectionActions(model)
            LazyColumn(
                modifier = Modifier.weight(1f).fillMaxWidth().tabWheel(model,false),
                contentPadding = PaddingValues(Design.Space.sm),
                verticalArrangement = Arrangement.spacedBy(Design.Space.xs),
            ) {
                tabStackSections(
                    stacks = stacks,
                    tabs = tabs,
                    model = model,
                ) { tab ->
                    BrowserTabRow(
                        rail = true,
                        tab = tab,
                        isSelected = tab.id == model.activeTabId,
                        onSelect = { model.tabControls.tap(tab.id) },
                        onClose = { model.closeTab(tab.id) },
                        model = model,
                    )
                }
            }
            HorizontalDivider(color = chrome.separator)
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(Design.Space.sm),
            ) {
                TextButton(
                    onClick = { model.showMenu = true },
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(Design.Size.hitMin),
                    colors = ButtonDefaults.textButtonColors(contentColor = chrome.text),
                ) {
                    Icon(Icons.Filled.MoreVert, contentDescription = null, tint = chrome.icon)
                    Spacer(modifier = Modifier.width(Design.Space.sm))
                    Text(stringResource(R.string.cd_menu), style = Design.Font.body)
                }
            }
        }
    }
}

@Composable
private fun TabletTopBar(model: BrowserModel, unified: Boolean = false) {
    val chrome = Design.chrome()
    val focusRequester = remember { FocusRequester() }
    val backLabel = stringResource(R.string.cd_back)
    val forwardLabel = stringResource(R.string.cd_forward)
    val reloadLabel = stringResource(R.string.cd_reload)
    val menuLabel = stringResource(R.string.cd_menu)
    val focus = androidx.compose.ui.platform.LocalFocusManager.current
    val addressLabel = stringResource(R.string.cd_address)
    val addressHintText = stringResource(R.string.address_hint)

    val address: @Composable androidx.compose.foundation.layout.RowScope.() -> Unit = {
        Row(
            modifier = Modifier
                .then(if (unified) Modifier.fillMaxWidth() else Modifier.weight(1f))
                .height(Design.Size.addressBarHeight)
                .clip(RoundedCornerShape(Design.Size.cornerMd))
                .background(if (model.isEditingAddress) chrome.fieldFocused else chrome.field)
                .padding(horizontal = Design.Space.md),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(Design.Space.xs),
        ) {
            org.gribble.browser.ui.shared.SiteBlocking(model) {
                Icon(
                    if (model.activeTab?.isPrivate==true) Icons.Filled.HistoryToggleOff else Icons.Filled.Public,
                    contentDescription = if (model.activeTab?.isPrivate==true) uiText("No-history tab") else null,
                    tint = chrome.accent,
                    modifier = Modifier.size(Design.Size.icon),
                )
            }
            org.gribble.browser.ui.shared.AddressSelection(model) {
                BasicTextField(
                    value = model.addressValue,
                    onValueChange = model::editAddress,
                    modifier = Modifier
                        .weight(1f)
                        .addressFocus(model, focusRequester)
                        .addressKeys(model,focus)
                        .semantics { contentDescription = addressLabel },
                    textStyle = Design.Font.body.copy(color = chrome.text),
                    keyboardOptions = KeyboardOptions(
                        keyboardType = KeyboardType.Uri,
                        imeAction = ImeAction.Go,
                    ),
                    keyboardActions = KeyboardActions(onGo = { model.submitAddress(); focus.clearFocus() }),
                    singleLine = true,
                    decorationBox = { inner ->
                        org.gribble.browser.ui.shared.AddressDisplay(model, addressHintText, Design.Font.body, inner)
                    },
                )
            }
        }

    }
    val bar = Modifier.fillMaxWidth().height(Design.Size.toolbarHeight)
        .background(chrome.toolbar).padding(horizontal = Design.Space.md)
    Row(modifier = bar,verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(Design.Space.sm)) {
        IconButton(
            onClick = { model.goBack() },
            enabled = model.canGoBack,
            modifier = Modifier.size(Design.Size.hitMin).semantics { contentDescription = backLabel },
        ) {
            Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = null, tint = chrome.icon)
        }
        IconButton(
            onClick = { model.goForward() },
            enabled = model.canGoForward,
            modifier = Modifier.size(Design.Size.hitMin).semantics { contentDescription = forwardLabel },
        ) {
            Icon(Icons.AutoMirrored.Filled.ArrowForward, contentDescription = null, tint = chrome.icon)
        }
        IconButton(
            onClick = { model.reload() },
            modifier = Modifier.size(Design.Size.hitMin).semantics { contentDescription = reloadLabel },
        ) {
            Icon(Icons.Filled.Refresh, contentDescription = null, tint = chrome.icon)
        }

        if (unified) Spacer(Modifier.weight(1f)) else address()
        org.gribble.browser.ui.shared.SiteThemeButton(model)
        org.gribble.browser.ui.shared.SearchButton(model)
        org.gribble.browser.ui.pages.DownloadsButton(model)
        org.gribble.browser.ui.shared.FeedbackButton(model)
        IconButton(
            onClick = { model.showMenu = true },
            modifier = Modifier.size(Design.Size.hitMin).semantics { contentDescription = menuLabel },
        ) {
            Icon(Icons.Filled.MoreVert, contentDescription = null, tint = chrome.icon)
        }
    }
    if (unified) Row(modifier=bar,verticalAlignment=Alignment.CenterVertically,content=address)
}
