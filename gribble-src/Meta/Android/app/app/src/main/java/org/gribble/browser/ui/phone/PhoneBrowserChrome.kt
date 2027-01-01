package org.gribble.browser.ui.phone

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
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
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Menu
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.scale
import androidx.compose.ui.focus.FocusRequester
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
import org.gribble.browser.ui.shared.OpenClankBrandBand
import org.gribble.browser.ui.shared.TabManager
import org.gribble.browser.ui.shared.OverflowMenu

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PhoneBrowserChrome(
    model: BrowserModel,
    contentPadding: Modifier = Modifier,
) {
    val chrome = Design.chrome()
    val focusRequester = remember { FocusRequester() }
    val layout = model.settings.effectivePhoneLayout
    val actions = model.settings.phoneActions
    val singleRow = layout == "top-single" || layout == "bottom-single"
    // Reserve room for the host even at 320 dp. Compact rows keep the
    // rightmost shortcut plus the manager and menu in the user's order.
    val compact = if (singleRow) {
        val shortcut = actions.lastOrNull { it != "tabs" && it != "menu" }
        actions.filter { it == shortcut || it == "tabs" || it == "menu" }
    } else emptyList()
    val topAddress = layout in setOf("top-single", "split", "top-strip", "traditional", "legacy-top", "legacy-sheet")
    val topStrip = layout == "top-strip" || layout == "traditional" || layout == "legacy-top"
    val bottomStrip = layout == "legacy-bottom"
    val bottomActions = layout in setOf("bottom-dual", "split", "top-strip", "legacy-bottom")
    val topActions = layout in setOf("traditional", "legacy-top", "legacy-sheet")
    val topChrome = topAddress || topStrip || topActions
    val bottomChrome = !topAddress || bottomStrip || bottomActions
    Box(Modifier.fillMaxSize().background(chrome.toolbar)) {
        Column(Modifier.fillMaxSize().then(contentPadding).imePadding()) {
            if (model.settings.showBand) OpenClankBrandBand()
            if (topStrip) HorizontalTabs(model, false)
            if (topAddress) PhoneAddressBar(model, focusRequester, compact)
            if (topActions) PhoneActions(model, actions)
            if (model.settings.showBand && topChrome && !bottomChrome)
                OpenClankBrandBand(Modifier.scale(-1f, 1f))
            Column(Modifier.weight(1f).fillMaxWidth()) {
                org.gribble.browser.ui.shared.SearchTools(model)
                org.gribble.browser.ui.shared.BookmarksBar(model)
                org.gribble.browser.ui.shared.DiagnosticsBar(model)
                if (model.settings.showProgress && model.isLoading) org.gribble.browser.ui.LoadProgressBar(model)
                Box(Modifier.weight(1f).fillMaxWidth().background(chrome.page)) {
                    PageViewport(model = model)
                }
            }
            if (model.settings.showBand && bottomChrome)
                OpenClankBrandBand(Modifier.scale(-1f, 1f))
            if (bottomStrip) HorizontalTabs(model, false)
            if (!topAddress) PhoneAddressBar(model, focusRequester, compact)
            if (bottomActions) PhoneActions(model, actions)
        }
    }

    if (model.showTabsSheet) TabManager(model)
    if (model.showMenu) {
        ModalBottomSheet(
            onDismissRequest = { model.showMenu = false },
            sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
            containerColor = chrome.sheet,
            contentColor = chrome.text,
        ) {
            OverflowMenu(model = model, phoneToolbarActions = true)
        }
    }
}

@Composable
private fun PhoneActions(model: BrowserModel, actions: List<String>) {
    Row(
        Modifier.fillMaxWidth().padding(horizontal = Design.Space.sm),
        horizontalArrangement = Arrangement.SpaceEvenly,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        actions.forEach { PhoneAction(model, it) }
    }
}

@Composable
private fun PhoneAddressBar(model: BrowserModel, focusRequester: FocusRequester, actions: List<String>) {
    if (model.isFinding) {
        org.gribble.browser.ui.shared.FindBar(model)
        if (actions.isNotEmpty()) PhoneActions(model, actions)
        return
    }
    Row(Modifier.fillMaxWidth().padding(horizontal = Design.Space.sm, vertical = 3.dp),
        verticalAlignment = Alignment.CenterVertically) {
        ModernAddressPill(model, focusRequester, Modifier.weight(1f), showReload = actions.isEmpty())
        if (!model.isEditingAddress)
            actions.forEach { PhoneAction(model, it) }
    }
}

@Composable
private fun PhoneAction(model: BrowserModel, action: String) {
    if (action == "downloads") return org.gribble.browser.ui.pages.DownloadsButton(model)
    val chrome = Design.chrome()
    val icon = when (action) {
        "back" -> Icons.AutoMirrored.Filled.ArrowBack
        "forward" -> Icons.AutoMirrored.Filled.ArrowForward
        "home" -> Icons.Filled.Home
        "reload" -> if (model.isLoading) Icons.Filled.Close else Icons.Filled.Refresh
        "menu" -> Icons.Filled.Menu
        else -> Icons.Filled.Add
    }
    val label = when (action) {
        "back" -> stringResource(R.string.cd_back)
        "forward" -> stringResource(R.string.cd_forward)
        "new-tab" -> stringResource(R.string.cd_new_tab)
        "tabs" -> stringResource(R.string.cd_tabs)
        "home" -> stringResource(R.string.cd_home)
        "reload" -> stringResource(if (model.isLoading) R.string.cd_stop else R.string.cd_reload)
        "menu" -> stringResource(R.string.cd_menu)
        else -> return
    }
    val enabled = when (action) {
        "back" -> model.canGoBack
        "forward" -> model.canGoForward
        else -> true
    }
    IconButton(enabled = enabled, onClick = {
        when (action) {
            "back" -> model.goBack()
            "forward" -> model.goForward()
            "new-tab" -> model.newTab()
            "tabs" -> {
                model.tabControls.capture()
                model.showTabsSheet = true
            }
            "home" -> model.goHome()
            "reload" -> if (model.isLoading) model.stop() else model.reload()
            "menu" -> model.showMenu = true
        }
    }) {
        if (action == "tabs") {
            Box(
                Modifier.size(26.dp)
                    .border(1.dp, chrome.icon, RoundedCornerShape(6.dp))
                    .semantics { contentDescription = label },
                contentAlignment = Alignment.Center,
            ) {
                Text(model.tabs.size.toString(), style = Design.Font.label, color = chrome.text)
            }
        } else {
            Icon(icon, label, tint = if (enabled) chrome.icon else chrome.muted.copy(alpha = .5f))
        }
    }
}

@Composable
private fun ModernAddressPill(
    model: BrowserModel,
    focusRequester: FocusRequester,
    modifier: Modifier,
    showReload: Boolean,
) {
    val chrome = Design.chrome()
    val addressLabel = stringResource(R.string.cd_address)
    val url = if (model.isEditingAddress) model.addressFieldText
    else model.activeTab?.url?.ifEmpty { stringResource(R.string.address_hint) } ?: stringResource(R.string.address_hint)
    val secure = model.activeTab?.native != true && model.activeTab?.url?.startsWith("https://") == true

    val focus = androidx.compose.ui.platform.LocalFocusManager.current

    Row(
        modifier = modifier
            .height(Design.Size.addressBarHeight)
            .clip(RoundedCornerShape(Design.Size.cornerPill))
            .background(if (model.isEditingAddress) chrome.fieldFocused else chrome.field)
            .padding(horizontal = Design.Space.sm),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        org.gribble.browser.ui.shared.SiteBlocking(model) {
            Icon(
                if (secure) Icons.Filled.Lock else Icons.Filled.Public,
                contentDescription = if (model.activeTab?.native == true) uiText("Gribble engine") else if (secure) stringResource(R.string.secure) else stringResource(R.string.insecure),
                tint = chrome.muted,
                modifier = Modifier.size(16.dp),
            )
        }
        // URL
        org.gribble.browser.ui.shared.AddressSelection(model) {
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
        }
        if (model.isEditingAddress) {
            IconButton(onClick = {
                model.addressFieldText = model.activeTab?.url.orEmpty()
                focus.clearFocus()
                model.isEditingAddress = false
            }) {
                Icon(Icons.Filled.Close, contentDescription = stringResource(R.string.cd_cancel_address), tint = chrome.icon)
            }
        } else if (showReload) {
            PhoneAction(model, "reload")
        }
    }
}
