package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.runtime.*
import org.gribble.browser.model.BrowserModel

@Composable
private fun CountSetting(label: String, value: String, maximum: Int = 9999, save: (String) -> Unit) {
    var draft by remember { mutableStateOf(value) }
    Field(label,draft) { input ->
        if (input.length<=maximum.toString().length && input.all { it in '0'..'9' }) {
            draft=input
            input.toIntOrNull()?.takeIf { it in 1..maximum }?.let { save(it.toString()) }
        }
    }
    if ((draft.toIntOrNull() ?: 0) !in 1..maximum) Note(uiText("Enter 1 to %1. Current value is %2.", maximum, value))
}

@Composable
internal fun TabSettings(model: BrowserModel) {
    val prefs=model.settings
    Section("Tab strip") {
        val horizontal = linkedMapOf("top" to uiText("Top"),"bottom" to uiText("Bottom"))
        val phoneLayouts = linkedMapOf(
            "bottom-dual" to uiText("Bottom address and controls"),
            "top-single" to uiText("Top single row"),
            "bottom-single" to uiText("Bottom single row"),
            "split" to uiText("Top address and bottom controls"),
            "top-strip" to uiText("Top tabs and address, bottom controls"),
            "traditional" to uiText("Traditional tab strip"),
            "legacy-top" to uiText("Top tab bar"),
            "legacy-bottom" to uiText("Bottom tab bar"),
            "legacy-sheet" to uiText("Tab list only"),
        )
        Choice(uiText("Phone layout"), prefs.effectivePhoneLayout, phoneLayouts) {
            if (it.startsWith("legacy-")) prefs.phoneTabs = it.removePrefix("legacy-")
            else prefs.phoneToolbarLayout = it
        }
        val actions = linkedMapOf(
            "back" to uiText("Back"), "forward" to uiText("Forward"), "new-tab" to uiText("New tab"),
            "tabs" to uiText("Tab manager"), "menu" to uiText("Menu"), "reload" to uiText("Reload or stop"),
            "home" to uiText("Home"), "downloads" to uiText("Downloads"),
        )
        prefs.phoneActions.forEachIndexed { index, action ->
            val options = if (action == "tabs" || action == "menu") actions.filterKeys { it in prefs.phoneActions } else actions
            Choice(uiText("Phone action slot %1", index + 1), action, options) { prefs.setPhoneAction(index, it) }
        }
        Choice(uiText("Wide screen tab bar"),prefs.wideTabs,horizontal + mapOf("left" to uiText("Left"),"right" to uiText("Right"),
            "unified" to uiText("Unified side panel"))) { prefs.wideTabs=it }
        Note(uiText("Wide layouts start at 834 dp. The unified panel puts navigation and tabs together on the left."))
        Choice(uiText("Show tab stacks"),prefs.stackPresentation,linkedMapOf(
            "two-level" to uiText("In a second row"),"accordion" to uiText("Inline"),"compact" to uiText("One tab per stack"))) {
            prefs.stackPresentation=it
        }
        Note(when (prefs.stackPresentation) {
            "compact" -> uiText("On a top or bottom tab bar, tap the active stack to pick another tab.")
            "two-level" -> uiText("On a top or bottom tab bar, the active stack has its own row.")
            else -> uiText("On a top or bottom tab bar, tap a stack to expand or collapse it in place.")
        })
        if (prefs.effectivePhoneLayout in setOf("top-strip", "traditional", "legacy-top", "legacy-bottom") || prefs.wideTabs in horizontal) {
            Choice(uiText("Horizontal tab alignment"),prefs.horizontalAlignment,
                mapOf("left" to uiText("Left"),"center" to uiText("Center"),"right" to uiText("Right"))) { prefs.horizontalAlignment=it }
            Choice(uiText("When tabs do not fit"),prefs.tabOverflow,mapOf("shrink-then-scroll" to uiText("Shrink, then scroll"),
                "fixed-width-scroll" to uiText("Keep width and scroll"))) { prefs.tabOverflow=it }
            BackgroundRange(uiText("Minimum active tab width"),prefs.activeMinimum.toDouble(),60.0,480.0,1.0," dp") {
                prefs.activeMinimum=kotlin.math.round(it).toInt().coerceIn(60,480).toString()
            }
            Toggle(uiText("Always leave room for the close button"),prefs.reserveTabCloseSpace) { prefs.reserveTabCloseSpace=it }
            Toggle(uiText("Limit horizontal tab width"),prefs.limitTabWidth,uiText("Turn off to fill available space.")) { prefs.limitTabWidth=it }
            if (prefs.limitTabWidth) BackgroundRange(uiText("Maximum tab width"),prefs.maximumTabWidth.toDouble(),
                72.0,1200.0,1.0," dp") { prefs.maximumTabWidth=kotlin.math.round(it).toInt().coerceIn(72,1200).toString() }
        }
        Toggle(uiText("Drag to stack tabs"),prefs.dragStacks,
            uiText("On a top or bottom bar, drag a tab icon onto a tab or stack. Release when the outline fills.")) {
            prefs.dragStacks=it
        }
        if (prefs.dragStacks) BackgroundRange(uiText("Stack hover delay"),prefs.stackDelay.toDouble(),100.0,2000.0,50.0," ms") {
            prefs.stackDelay=kotlin.math.round(it).toInt().coerceIn(100,2000).toString()
        }
        Toggle(uiText("Name new foreground stacks"),prefs.autoNameStack,
            uiText("Open the name editor when a new stack includes the active tab.")) { prefs.autoNameStack=it }
        Toggle(uiText("Edit addresses in tabs"),prefs.inlineTabAddress,uiText("Double tap a tab to edit its address in place. Experimental.")) {
            prefs.inlineTabAddress=it
        }
        if (!prefs.inlineTabAddress) Choice(uiText("Double tap a tab"),prefs.doubleTapTab,
            mapOf("rename" to uiText("Rename it"),"close" to uiText("Close it"),"ignore" to uiText("Do nothing"))) { prefs.doubleTapTab=it }
        Choice(uiText("Close buttons"),prefs.closeButtons,mapOf("selected-or-hover" to uiText("Selected or hovered"),
            "always" to uiText("Every tab"),"never" to uiText("Hidden"))) { prefs.closeButtons=it }
        if (prefs.closeButtons!="never")
            Choice(uiText("Close button side"),prefs.closeSide,mapOf("left" to uiText("Left"),"right" to uiText("Right"))) { prefs.closeSide=it }
        Toggle(uiText("Notice title changes in background tabs"),prefs.detectTabTitles) { prefs.detectTabTitles=it }
        Toggle(uiText("Show unread indicators"),prefs.showUnread,uiText("Mark tabs opened in the background until you view them.")) { prefs.showUnread=it }
        if (prefs.showUnread) Choice(uiText("Unread indicator appearance"),prefs.unreadStyle,
            mapOf("dot" to uiText("Dot"),"corner" to uiText("Corner marker"),"underline" to uiText("Underline"))) { prefs.unreadStyle=it }
        Toggle(uiText("Dim sleeping tabs"),prefs.dimSleepingTabs) { prefs.dimSleepingTabs=it }
        Toggle(uiText("Compact tabs"),prefs.compactTabs,uiText("Show one line per tab.")) { prefs.compactTabs=it }
        Toggle(uiText("Hide pinned tab titles"),prefs.hidePinnedTitles,uiText("Pin a tab from its menu to keep it first in its group.")) { prefs.hidePinnedTitles=it }
        Choice(uiText("Page loading indicator"),prefs.tabLoading,mapOf("favicon-spinner" to uiText("Spinner"),"progress-bar" to uiText("Bar"),
            "favicon-progress" to uiText("Ring"),"none" to uiText("None"))) { prefs.tabLoading=it }
        Toggle(uiText("Allow multi-selection"),prefs.multiSelect,uiText("Hold a tab to select it, then tap others to stack or close them.")) {
            prefs.multiSelect=it
            if (!it) model.tabControls.clearSelection()
        }
        if (prefs.multiSelect) Toggle(uiText("Include the active tab when starting a selection"),prefs.includeActive) { prefs.includeActive=it }
    }
    Section("Opening and closing tabs") {
        Choice(uiText("Load background tabs"),prefs.tabLoadPolicy,linkedMapOf(
            "on-open" to uiText("On open"),
            "on-focus" to uiText("On first focus"),
            "after-threshold" to uiText("On first focus after a limit"))) { prefs.tabLoadPolicy=it }
        if (prefs.tabLoadPolicy=="after-threshold")
            CountSetting(uiText("Loaded tab limit"),prefs.effectiveTabThreshold.toString(),65535) { prefs.tabLoadThreshold=it }
        Note(uiText("Selecting a tab or showing it in a tile loads it. Native Gribble tabs wait for a visible surface."))
        Toggle(uiText("Focus the page when a new tab opens"),prefs.focusPageOnNewTab,
            uiText("Leave off to start typing in the address bar.")) { prefs.focusPageOnNewTab=it }
        Choice(uiText("New tab position"),prefs.tabPosition,linkedMapOf("after-related" to uiText("After the related tab"),
            "after-active" to uiText("After the active tab"),"last" to uiText("At the end"),"stack-related" to uiText("End of current stack"))) { prefs.tabPosition=it }
        Choice(uiText("Duplicate position"),prefs.duplicatePosition,mapOf("next-to-original" to uiText("Next to original"),"last" to uiText("At the end"))) {
            prefs.duplicatePosition=it
        }
        Note(uiText("Tabs stay grouped by stack. Pinned tabs come first."))
        Toggle(uiText("Open new tabs in the current stack"),prefs.inheritStack || prefs.tabPosition=="stack-related",
            uiText("End of current stack always groups new tabs.")) {
            if (!it && prefs.tabPosition=="stack-related") prefs.tabPosition="last"
            prefs.inheritStack=it
        }
        Toggle(uiText("Open radial menu links in background"),prefs.backgroundLinks) { prefs.backgroundLinks=it }
        Toggle(uiText("Activate a related tab when closing"),prefs.relatedOnClose) { prefs.relatedOnClose=it }
        Choice(if (prefs.relatedOnClose) uiText("Otherwise select") else uiText("After closing"),prefs.afterClose,
            mapOf("right-in-tab-order" to uiText("Next in order"),"left-in-tab-order" to uiText("Previous in order"),"recently-used" to uiText("Most recently used"))) {
            prefs.afterClose=it
        }
        Toggle(uiText("Tap the active tab to switch to the previous tab"),prefs.activeToPrevious) { prefs.activeToPrevious=it }
        Toggle(uiText("Keep Gribble open after closing the last tab"),prefs.keepOpen,uiText("Return to the dashboard.")) { prefs.keepOpen=it }
        Toggle(uiText("Confirm when closing many tabs"),prefs.confirmTabs) { prefs.confirmTabs=it }
        if (prefs.confirmTabs) CountSetting(uiText("Ask when closing this many tabs"),prefs.confirmCount) { prefs.confirmCount=it }
    }
    Section("Audio across tabs") {
        val audio = model.engine.audio
        if (audio.supported) {
            Choice(uiText("Playback"),prefs.tabAudioPolicy,org.gribble.browser.engine.audioPolicies) {
                prefs.tabAudioPolicy=it
                audio.refresh()
            }
            Note(uiText("Mute individual tabs from their tab menu. Manual mute stays on when switching tabs."))
            if (prefs.tabAudioPolicy=="prioritize-active") {
                Note(uiText("Gribble detects sound directly."))
                Note(if (prefs.javaScriptEnabled) uiText("WebView tabs check audio and video in the active page and same-origin frames. Web Audio and other frames may be missed.")
                    else uiText("Turn on JavaScript to detect playback in WebView tabs."))
            }
        } else Note(uiText("This WebView does not support muting individual tabs."))
    }
    Section("Tab cycler") {
        Choice(uiText("Cycle tabs in"),prefs.cycleOrder,mapOf("tab-order" to uiText("Tab strip order"),"recently-used" to uiText("Recently used order"))) { prefs.cycleOrder=it }
        Toggle(uiText("Show the cycler for Ctrl+Tab"),prefs.showCycler,uiText("Release Ctrl to switch. Escape cancels. You can also open the cycler from the tab list.")) {
            prefs.showCycler=it
        }
        Choice(uiText("Tab switcher style"),prefs.cycleStyle,linkedMapOf(
            "list" to uiText("List"),"thumbnails" to uiText("List with preview"),"album-cover" to uiText("Album Cover"))) {
            prefs.albumCover=it=="album-cover"
            prefs.cyclePreview=it=="thumbnails"
            if (!prefs.keepSnapshots) model.tabControls.clearPreviews()
        }
        Toggle(uiText("Inline tab thumbnails"),prefs.thumbnails) {
            prefs.thumbnails=it
            if (!prefs.keepSnapshots) model.tabControls.clearPreviews()
        }
        if (prefs.thumbnails) Range(uiText("Thumbnail height"),prefs.thumbnailHeight.toDouble(),24.0,48.0,unit=uiText(" dp")) {
            prefs.thumbnailHeight=it.toInt().toString()
        }
        Toggle(uiText("Tab previews on hover"),prefs.hoverPreview,
            uiText("Hover over a tab or choose Preview tab in its menu. Sleeping tabs stay asleep.")) {
            prefs.hoverPreview=it
            if (!prefs.keepSnapshots) model.tabControls.clearPreviews()
        }
        if (prefs.hoverPreview) Toggle(uiText("Memory estimates in previews"),prefs.previewMemory,
            uiText("Gribble reports shared memory. WebView has no per-tab estimate.")) { prefs.previewMemory=it }
        Toggle(uiText("Switch tabs with the mouse wheel"),prefs.wheelSwitch,
            uiText("Roll over the tab bar. Alt or the right mouse button always cycles. Shift scrolls instead.")) { prefs.wheelSwitch=it }
        if (prefs.keepSnapshots) Note(uiText("Snapshots stay in memory for up to 16 regular web pages. No-history tabs are excluded."))
        CountSetting(uiText("Treat tabs as inactive after (days)"),prefs.inactiveDays,3650) { prefs.inactiveDays=it }
    }
}
