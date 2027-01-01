package org.gribble.browser.data

import org.json.JSONObject
import kotlin.reflect.KMutableProperty1

// Desktop position maps to the wide layout. The phone has a separate tab list mode.
internal val phonePlacements = listOf("sheet", "top", "bottom")
private val widePositions = setOf("top", "bottom", "left", "right")
private val tabFlags = mapOf(
    "detectPageTitleNotifications" to UserSettings::detectTabTitles,
    "showUnreadIndicators" to UserSettings::showUnread,
    "dimHibernatedTabs" to UserSettings::dimSleepingTabs,
    "inlineAddressEditing" to UserSettings::inlineTabAddress,
    "reserveTabCloseSpace" to UserSettings::reserveTabCloseSpace,
    "limitTabWidth" to UserSettings::limitTabWidth,
    "compactTabStyle" to UserSettings::compactTabs,
    "hidePinnedTabTitles" to UserSettings::hidePinnedTitles,
    "showTitleBarOnEachTile" to UserSettings::tileTitles,
    "tilingEnabled" to UserSettings::dragTiles,
    "stackingEnabled" to UserSettings::dragStacks,
    "autoOpenStackEditor" to UserSettings::autoNameStack,
    "focusPageOnNewTab" to UserSettings::focusPageOnNewTab,
    "openNewTabsInCurrentStack" to UserSettings::inheritStack,
    "activateRelatedTabOnClose" to UserSettings::relatedOnClose,
    "openLinksInBackground" to UserSettings::backgroundLinks,
    "keepWindowOpenOnLastTab" to UserSettings::keepOpen,
    "confirmCloseTabs" to UserSettings::confirmTabs,
    "showTabPreviewPopup" to UserSettings::hoverPreview,
    "showTabMemoryUsage" to UserSettings::previewMemory,
    "switchTabsByScrolling" to UserSettings::wheelSwitch,
    "showTabThumbnails" to UserSettings::thumbnails,
    "showTabCycler" to UserSettings::showCycler,
    "minimizeActiveTab" to UserSettings::activeToPrevious,
    "tabSelectionEnabled" to UserSettings::multiSelect,
    "includeActiveTabInInitialSelection" to UserSettings::includeActive
)

private class TabChoice(
    val key: String,
    val pref: KMutableProperty1<UserSettings, String>,
    vararg val values: String
)

private val tabChoices = listOf(
    TabChoice("unreadIndicatorStyle", UserSettings::unreadStyle, "dot", "corner", "underline"),
    TabChoice("tabStackPresentation", UserSettings::stackPresentation, "two-level", "accordion", "compact"),
    TabChoice("tabOverflowMode", UserSettings::tabOverflow, "shrink-then-scroll", "fixed-width-scroll"),
    TabChoice("horizontalTabAlignment", UserSettings::horizontalAlignment, "left", "center", "right"),
    TabChoice("tabCloseButtonSide", UserSettings::closeSide, "left", "right"),
    TabChoice("closeTabActivationPolicy", UserSettings::afterClose, "right-in-tab-order", "left-in-tab-order", "recently-used"),
    TabChoice("newTabPosition", UserSettings::tabPosition, "after-related", "after-active", "last", "stack-related"),
    TabChoice("duplicateTabPosition", UserSettings::duplicatePosition, "next-to-original", "last"),
    TabChoice("leafDoubleClickAction", UserSettings::doubleTapTab, "rename", "close", "ignore"),
    TabChoice("loadProgressMode", UserSettings::tabLoading, "favicon-spinner", "progress-bar", "favicon-progress", "none"),
    TabChoice("cycleOrder", UserSettings::cycleOrder, "tab-order", "recently-used"),
    TabChoice("audioPolicy", UserSettings::tabAudioPolicy, "play-all", "only-active", "prioritize-active")
)

private val tabNumbers = listOf(
    Triple("stackingDropDelayMs", UserSettings::stackDelay, 100..2000),
    Triple("activeTabMinimumWidth", UserSettings::activeMinimum, 60..480),
    Triple("maximumTabWidth", UserSettings::maximumTabWidth, 72..1200),
    Triple("confirmCloseTabThreshold", UserSettings::confirmCount, 1..9999),
    Triple("tabThumbnailHeight", UserSettings::thumbnailHeight, 24..48),
    Triple("inactiveTabDays", UserSettings::inactiveDays, 1..3650)
)

internal fun UserSettings.desktopTabs(): JSONObject {
    val position = if (wideTabs == "unified") "left" else wideTabs
    val tabs = JSONObject()
        .put("tabBarPosition",position)
        .put("everythingInSidebar",wideTabs == "unified")
        .put("verticalTabsEnabled",position == "left" || position == "right")
        .put("verticalTabsPosition",if (position == "right") "right" else "left")
    for ((key, pref) in tabFlags) tabs.put(key,pref.get(this))
    for (choice in tabChoices) tabs.put(choice.key,choice.pref.get(this))
    for ((key, pref, _) in tabNumbers) tabs.put(key,pref.get(this).toInt())
    val minutes = discardMinutes.toInt()
    tabs.put("automaticHibernationEnabled", minutes > 0)
        .put("automaticHibernationTimeoutMinutes", if (minutes == 0) 240 else minutes)
    return tabs.put("showTabCloseButton", closeButtons != "never")
        .put("tabCloseButtonPolicy", if (closeButtons == "always") "always" else "selected-or-hover")
        .put("cyclerPresentation", cycleStyle)
        .put("tabLoadPolicy",tabLoadPolicy)
        .put("tabLoadThreshold",effectiveTabThreshold)
}

internal fun prepareTabChanges(tabs: JSONObject): UserSettings.() -> Unit {
    val position = tabs.getString("tabBarPosition").also { require(it in widePositions) }
    val wide = if (tabs.getBoolean("everythingInSidebar")) "unified" else position
    val flags = tabFlags.map { (key, pref) -> pref to if (key=="reserveTabCloseSpace" && !tabs.has(key)) false else tabs.getBoolean(key) }
    val choices = tabChoices.map { choice ->
        choice.pref to tabs.getString(choice.key).also { require(it in choice.values) }
    }
    val numbers = tabNumbers.map { (key, pref, range) ->
        pref to tabs.getInt(key).also { require(it in range) }.toString()
    }
    val close = if (tabs.getBoolean("showTabCloseButton")) tabs.getString("tabCloseButtonPolicy")
        .also { require(it == "always" || it == "selected-or-hover") } else "never"
    val interval = tabs.getInt("automaticHibernationTimeoutMinutes")
    require(interval in 1..10080)
    val automatic = tabs.getBoolean("automaticHibernationEnabled")
    val presentation = tabs.getString("cyclerPresentation")
    require(presentation in setOf("thumbnails","list","album-cover"))
    val loadPolicy = tabs.optString("tabLoadPolicy","on-open")
    require(loadPolicy in setOf("on-open","on-focus","after-threshold"))
    val threshold = if (tabs.has("tabLoadThreshold")) tabs.getInt("tabLoadThreshold") else 10
    require(threshold in 1..65535)
    return {
        wideTabs = wide
        flags.forEach { (pref, value) -> pref.set(this,value) }
        choices.forEach { (pref, value) -> pref.set(this,value) }
        numbers.forEach { (pref, value) -> pref.set(this,value) }
        discardMinutes = if (automatic) interval.toString() else "0"
        closeButtons = close
        cyclePreview = presentation == "thumbnails"
        albumCover = presentation == "album-cover"
        tabLoadPolicy = loadPolicy
        tabLoadThreshold = threshold.toString()
    }
}
