package org.gribble.browser.ui.phone

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import org.gribble.browser.ui.shared.addressFocus
import org.gribble.browser.ui.shared.addressKeys
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.material.icons.filled.Public
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.ArrowForward
import androidx.compose.material.icons.automirrored.filled.MenuBook
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel
import org.gribble.browser.ui.PageViewport
import org.gribble.browser.ui.shared.HorizontalTabs
import org.gribble.browser.ui.shared.TabsSheet
import org.gribble.browser.ui.shared.OverflowMenu

/**
 * Modern phone chrome (user screenshots 2026-12-18): dark pill address bar,
 * five-action bottom bar (back / forward / new tab / tabs / menu).
 *
 * Quiet, no missing info: safe-area padding sits on the interactive rows;
 * the background fills the inset regions. Page content paints its own colors.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PhoneBrowserChrome(
    model: BrowserModel,
    contentPadding: Modifier = Modifier,
) {
    val chrome = Design.chrome()
    val focusRequester = remember { FocusRequester() }

    val bottom = model.settings.phoneTabs == "bottom"
    BoxWithConstraints(Modifier.fillMaxSize().background(chrome.root).then(contentPadding).imePadding()) {
        val tools = with(model.settings) {
            listOf(showHome, showFeedback, toolbarSearch && searchAsButton).count { it }
        }
        val theme = org.gribble.browser.data.appearanceHost(model.activeTab?.url.orEmpty()) != null
        // Leave at least 120 dp for the URL even with every optional tool enabled.
        val separate = tools > 0 && maxWidth - Design.Space.md * 2 < (196 + 48 * (tools + if (theme) 2 else 1)).dp
        val extraRow = separate && !model.isEditingAddress && !model.isFinding
        Column(Modifier.fillMaxSize()) {
            if (model.settings.phoneTabs == "top") HorizontalTabs(model,false)
            if (!bottom) PhoneAddressBar(model, focusRequester, separate)
            // Measure the address row first so suggestions and tab rows cannot
            // squeeze it off screen in landscape with the keyboard visible.
            Column(Modifier.weight(1f).fillMaxWidth()) {
                if (!bottom && extraRow) ExtraAddressTools(model)
                org.gribble.browser.ui.shared.SearchTools(model)
                org.gribble.browser.ui.shared.BookmarksBar(model)
                org.gribble.browser.ui.shared.DiagnosticsBar(model)
                if (model.settings.showBand) org.gribble.browser.ui.shared.OpenClankBrandBand()
                if (model.settings.showProgress && model.isLoading) org.gribble.browser.ui.LoadProgressBar(model)
                Box(Modifier.weight(1f).fillMaxWidth().background(chrome.page)) {
                    PageViewport(model = model)
                }
                ModernBottomBar(model = model)
                if (bottom && extraRow) ExtraAddressTools(model)
                if (bottom) HorizontalTabs(model,false)
            }
            if (bottom) PhoneAddressBar(model, focusRequester, separate)
        }
    }

    if (model.showTabsSheet) {
        ModalBottomSheet(
            onDismissRequest = { model.showTabsSheet = false;model.tabControls.clearSelection() },
            containerColor = chrome.sheet,
            contentColor = chrome.text,
        ) {
            TabsSheet(model = model)
        }
    }
    if (model.showMenu) {
        ModalBottomSheet(
            onDismissRequest = { model.showMenu = false },
            containerColor = chrome.sheet,
            contentColor = chrome.text,
        ) {
            OverflowMenu(model = model)
        }
    }
}

@Composable
private fun PhoneAddressBar(model: BrowserModel, focusRequester: FocusRequester, separateTools: Boolean) {
    if (model.isFinding) org.gribble.browser.ui.shared.FindBar(model)
    else Box(Modifier.fillMaxWidth().padding(horizontal = Design.Space.md, vertical = Design.Space.sm)) {
        ModernAddressPill(model, focusRequester, separateTools)
    }
}

@Composable
private fun ExtraAddressTools(model: BrowserModel) {
    Row(Modifier.fillMaxWidth().padding(horizontal = Design.Space.md),
        horizontalArrangement = Arrangement.End, verticalAlignment = Alignment.CenterVertically) {
        AddressTools(model)
    }
}

@Composable
private fun ModernAddressPill(
    model: BrowserModel,
    focusRequester: FocusRequester,
    separateTools: Boolean,
) {
    val chrome = Design.chrome()
    val addressLabel = stringResource(R.string.cd_address)
    val url = if (model.isEditingAddress) model.addressFieldText
    else model.activeTab?.url?.ifEmpty { stringResource(R.string.address_hint) } ?: stringResource(R.string.address_hint)
    val secure = model.activeTab?.native != true && model.activeTab?.url?.startsWith("https://") == true

    val focus = androidx.compose.ui.platform.LocalFocusManager.current

    Row(
        modifier = Modifier
            .fillMaxWidth()
            .height(Design.Size.addressBarHeight)
            .clip(RoundedCornerShape(Design.Size.cornerPill))
            .background(if (model.isEditingAddress) chrome.fieldFocused else chrome.field)
            .padding(horizontal = Design.Space.sm),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        // App mark (screenshots: rounded colorful tile)
        Box(
            modifier = Modifier
                .size(28.dp)
                .clip(RoundedCornerShape(8.dp))
                .background(
                    androidx.compose.ui.graphics.Brush.linearGradient(
                        listOf(Design.Brand.gold, Design.Brand.cyan, Design.Brand.pink),
                    ),
                )
                .clickable { model.goHome() },
            contentAlignment = Alignment.Center,
        ) {
            Text(if (model.activeTab?.isPrivate == true) uiText("H−") else uiText("G"), style = Design.Font.ui(14, androidx.compose.ui.text.font.FontWeight.Bold), color = Color.White)
        }
        org.gribble.browser.ui.shared.SiteBlocking(model) {
            Icon(
                if (secure) Icons.Filled.Lock else Icons.Filled.Public,
                contentDescription = if (model.activeTab?.native == true) uiText("Gribble engine") else if (secure) stringResource(R.string.secure) else stringResource(R.string.insecure),
                tint = chrome.muted,
                modifier = Modifier.size(16.dp),
            )
        }
        // URL
        BasicTextField(
            value = model.addressValue,
            onValueChange = model::editAddress,
            singleLine = true,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri, imeAction = ImeAction.Go),
            keyboardActions = KeyboardActions(onGo = {
                model.submitAddress()
                focus.clearFocus()
            }),
            textStyle = Design.Font.address.copy(color = chrome.text),
            cursorBrush = SolidColor(chrome.accent),
            modifier = Modifier
                .weight(1f)
                .addressFocus(model, focusRequester)
                .addressKeys(model,focus)
                .semantics { contentDescription = addressLabel },
            decorationBox = { inner ->
                org.gribble.browser.ui.shared.AddressDisplay(model, url, Design.Font.address, inner)
            },
        )
        if (model.isEditingAddress) {
            IconButton(onClick = {
                model.addressFieldText = model.activeTab?.url.orEmpty()
                focus.clearFocus()
                model.isEditingAddress = false
            }) {
                Icon(Icons.Filled.Close, contentDescription = stringResource(R.string.cd_cancel_address), tint = chrome.icon)
            }
        } else {
            org.gribble.browser.ui.shared.SiteThemeButton(model)
            if (!separateTools) AddressTools(model)
            IconButton(onClick = { if (model.isLoading) model.stop() else model.reload() }) {
                Icon(
                    Icons.Filled.Refresh,
                    contentDescription = if (model.isLoading) stringResource(R.string.cd_stop) else stringResource(R.string.cd_reload),
                    tint = chrome.icon,
                    modifier = Modifier.size(20.dp),
                )
            }
        }
    }
}

@Composable
private fun AddressTools(model: BrowserModel) {
    val chrome = Design.chrome()
    org.gribble.browser.ui.shared.SearchButton(model)
    org.gribble.browser.ui.shared.FeedbackButton(model)
    if (model.settings.showHome) IconButton(onClick = { model.goHome() }) {
        Icon(
            Icons.AutoMirrored.Filled.MenuBook,
            contentDescription = stringResource(R.string.cd_home),
            tint = chrome.icon,
            modifier = Modifier.size(20.dp),
        )
    }
}

@Composable
private fun ModernBottomBar(model: BrowserModel, modifier: Modifier = Modifier) {
    val chrome = Design.chrome()
    Column(
        modifier = modifier
            .fillMaxWidth()
            .background(chrome.root),
    ) {
        HorizontalDivider(color = chrome.divider)
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .height(Design.Size.bottomBarHeight)
                .padding(horizontal = Design.Space.sm),
            horizontalArrangement = Arrangement.SpaceEvenly,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            BottomAction(
                icon = { Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = null, tint = chrome.icon, modifier = Modifier.size(22.dp)) },
                label = stringResource(R.string.cd_back),
                enabled = model.canGoBack,
                onClick = { model.goBack() },
            )
            BottomAction(
                icon = { Icon(Icons.AutoMirrored.Filled.ArrowForward, contentDescription = null, tint = chrome.icon, modifier = Modifier.size(22.dp)) },
                label = stringResource(R.string.cd_forward),
                enabled = model.canGoForward,
                onClick = { model.goForward() },
            )
            // New tab (+)
            BottomAction(
                icon = { Icon(Icons.Filled.Add, contentDescription = null, tint = chrome.icon, modifier = Modifier.size(26.dp)) },
                label = stringResource(R.string.cd_new_tab),
                onClick = { model.newTab() },
            )
            val tabsLabel = stringResource(R.string.cd_tabs)
            Box(
                modifier = Modifier
                    .size(Design.Size.hitMin)
                    .clickable { model.tabControls.capture(); model.showTabsSheet = true }
                    .semantics { contentDescription = tabsLabel },
                contentAlignment = Alignment.Center,
            ) {
                Box(
                    modifier = Modifier
                        .border(2.dp, chrome.icon, RoundedCornerShape(8.dp))
                        .padding(horizontal = 8.dp, vertical = 4.dp),
                ) {
                    Text(
                        text = model.tabs.size.toString(),
                        style = Design.Font.ui(13, androidx.compose.ui.text.font.FontWeight.SemiBold),
                        color = chrome.text,
                    )
                }
            }
            BottomAction(
                icon = { Icon(Icons.Filled.MoreVert, contentDescription = null, tint = chrome.icon, modifier = Modifier.size(22.dp)) },
                label = stringResource(R.string.cd_menu),
                onClick = { model.showMenu = true },
            )
        }
    }
}

@Composable
private fun BottomAction(
    icon: @Composable () -> Unit,
    label: String,
    enabled: Boolean = true,
    onClick: () -> Unit,
) {
    Box(
        modifier = Modifier
            .size(Design.Size.hitMin)
            .clickable(enabled = enabled, onClick = onClick)
            .then(Modifier.semantics { contentDescription = label }),
        contentAlignment = Alignment.Center,
    ) {
        icon()
    }
}
