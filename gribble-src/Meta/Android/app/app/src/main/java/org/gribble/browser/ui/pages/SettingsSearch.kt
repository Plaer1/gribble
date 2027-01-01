package org.gribble.browser.ui.pages

import org.gribble.browser.uiText

import androidx.compose.foundation.ScrollState
import androidx.compose.runtime.staticCompositionLocalOf

internal class Destination(val title: String, val scroll: ScrollState, var positioned: Boolean = false)
internal val LocalDestination = staticCompositionLocalOf<Destination?> { null }

private val patternContext = setOf("browser","background","backgrounds","pattern","patterns","preview")

internal data class SectionLink(val panel: Panel, val title: String, val terms: String = "", val pattern: String? = null) {
    fun match(query: String): Boolean {
        val source = (if (pattern != null) "$title $terms" else "${panel.title} $title ${terms.ifBlank { panel.terms }}")
        val index = "$source ${uiText(panel.title)} ${uiText(panel.detail)} ${sectionTitle(title)}".lowercase()
        val compact = index.filter(Char::isLetterOrDigit)
        val words = query.lowercase().split(Regex("[^\\p{L}\\p{N}\\p{M}]+")).filter(String::isNotEmpty)
        val keywords = if (pattern == null) words else words.filterNot { it in patternContext }
        return keywords.isNotEmpty() && keywords.all { it in index || it in compact }
    }
}

internal fun List<SectionLink>.ranked(query: String): List<SectionLink> {
    val term = query.trim()
    return filter { it.match(term) }.sortedBy {
        when {
            it.title.equals(term,true) || sectionTitle(it.title).equals(term,true) -> 0
            it.title.startsWith(term,true) || sectionTitle(it.title).startsWith(term,true) -> 1
            it.title.contains(term,true) || sectionTitle(it.title).contains(term,true) -> 2
            it.panel.title.equals(term,true) || uiText(it.panel.title).equals(term,true) -> 3
            else -> 4
        }
    }
}

internal fun patternLinks(patterns: List<org.json.JSONObject>) = buildMap {
    for (effect in patterns) {
        val key = effect.getString("key")
        if (key == "none") continue
        val labels = effect.getJSONArray("controls").objects().filterNot { it.optBoolean("hidden") }
            .joinToString(" ") { control ->
                val names = control.optJSONObject("labels")
                val options = control.optJSONArray("options")
                buildList {
                    add(control.getString("label") + " " + uiText(control.getString("label")))
                    if (names!=null) for (id in names.keys()) add(names.getString(id) + " " + uiText(names.getString(id)))
                    options?.objects()?.forEach { add(it.getString("label") + " " + uiText(it.getString("label"))) }
                }.joinToString(" ")
            }
        put(effect.getString("title"), SectionLink(Panel.Background,effect.getString("title"),labels,key))
    }
}

internal fun searchableSections(patterns: List<org.json.JSONObject>, currentSite: Boolean) = buildList {
    fun addGroup(panel: Panel, title: String, terms: String = "") = add(SectionLink(panel,title,terms))
    addGroup(Panel.Appearance,"Display and video","refresh rate fps vsync gpu video tools upscaling sharpen frame generation blend interpolation")
    addGroup(Panel.Appearance,"Page scrollbars","always show fading scrollbars webview scroll indicators")
    addGroup(Panel.Appearance,"Browser theme","system light dark website appearance prefers color scheme browser colors original midnight paper cyberpunk retrowave forest ocean ume copper terminal giblets lavender gpt claude cute open clank reduced emojis sleeping tabs brand band loading progress phone home page toolbar bookmarks bar find tabs tab search")
    addGroup(Panel.Appearance,"Website size","site text size page zoom default website font scale host exceptions overrides filter sites reset all private no history reset")
    addGroup(Panel.Appearance,"Browser interface","font family system comic clank ${org.gribble.browser.data.desktopFonts.values.joinToString(" ")} text size compact density regular specify edge hardness chrome roundness reset corners")
    addGroup(Panel.Appearance,"Dashboard widgets","clock date notes blocking summary resources memory open stacks weather city temperature order half full width new tab")
    addGroup(Panel.Appearance,"Favorites","bookmarks dashboard folder custom links new tab edit add remove reorder most visited recent history")
    addGroup(Panel.Appearance,"Dashboard files","import export version 3 backup restore transfer json")
    addGroup(Panel.Dark,"Dark Reader","website appearance recolor force dark site overrides filter sites reset all theme engine dynamic static CSS SVG filter light keep sites own mode background")
    if (currentSite) addGroup(Panel.Dark,"Current site","policy export generated css add remove enabled disabled sites engine mode manual choice matched pattern preset profile")
    if (currentSite) addGroup(Panel.Dark,"Element styles","background picker card dark mode picker invert element website remove")
    addGroup(Panel.Dark,"Light and color","brightness contrast grayscale sepia exact values reset light dark palette scheme page background text selection scrollbar picker hex hue saturation style system form controls")
    addGroup(Panel.Dark,"Typography and CSS","custom page font family text stroke stylesheet")
    addGroup(Panel.Dark,"Site rules","always enable disable default exceptions list recolor local HTML open file pages" +
        if (org.gribble.browser.BuildConfig.HAS_RENDERER) " pdf viewer documents" else "")
    addGroup(Panel.Dark,"Presets and site profiles","pattern named custom themes save overwrite edit copy preset independent site colors priority reorder move")
    addGroup(Panel.Dark,"Automation","schedule scheduling automatic behavior pause resume system activation deactivation time hours overnight location latitude longitude clear coordinates solar sunset sunrise match browser theme")
    addGroup(Panel.Dark,"Compatibility data","updates automatic local fixes detection dark sites dynamic static inversion restore bundled interval")
    addGroup(Panel.Dark,"Backup and reset","import export settings compatibility notes restore defaults")
    addGroup(Panel.Background,"Browser background","patterns preview full screen emoji drift while loading wallpaper kitchen animated")
    addAll(patternLinks(patterns).values)
    addGroup(Panel.Background,"Website background","use browser pattern on recolored websites emoji drift wallpaper darkened light Dark Reader dynamic static CSS SVG")
    addGroup(Panel.Background,"Color and motion","base color ink picker hex hue saturation brightness intensity gain overall size numeric value low motion pause animation")
    addGroup(Panel.Search,"Search engines","default provider no history private address bar dashboard new tab keep last selected engine selected text background")
    addGroup(Panel.Search,"Image search","reverse image engine upload page photos")
    addGroup(Panel.Search,"Search field","separate toolbar button icon keep retain typed text")
    addGroup(Panel.Search,"Suggestions","autocomplete completion direct site bookmark nickname remote service address search field dashboard")
    addGroup(Panel.Search,"Local search shortcuts","bookmarks history tabs nickname")
    addGroup(Panel.Search,"Manage search engines","custom export backup json enable hide restore move provider name nickname url template method form post parameters get suggestions url opensearch response format image search URL imageDataBase64")
    if (org.gribble.browser.BuildConfig.HAS_RENDERER)
        addGroup(Panel.Tabs,"Browser engine","renderer default new regular no history tabs gribble android system webview experimental")
    addGroup(Panel.Tabs,"Tabs and stacks","drag and drop tiling show title bar each tile remove pane tile layout split side new tab url homepage blank page specific")
    addGroup(Panel.Tabs,"Tab strip","drag to stack tabs hover delay name new foreground stacks auto editor show tab stacks presentation accordion inline second row two level one tab per stack close buttons side hover compact pinned titles loading indicator progress selection multiple rail tablet phone wide screen tab bar position top bottom left right unified side panel horizontal alignment center limit maximum width overflow shrink scroll minimum active dim sleeping hibernated unread dot corner marker underline background title changes notification rename double tap click inline edit addresses experimental")
    addGroup(Panel.Tabs,"Opening and closing tabs","focus page new tab keyboard address bar open links background radial new position current stack duplicate related activate previous after close last confirm threshold loaded limit load focus")
    addGroup(Panel.Tabs,"Audio across tabs","playback sound mute unmute prioritize active background media")
    addGroup(Panel.Tabs,"Tab cycler","mouse wheel scroll shift alt hover memory estimates ctrl tab switch order recently used inactive days preview thumbnail height inline keyboard album cover switcher")
    addGroup(Panel.Tabs,"Startup","restore tiled panes split layout lazy load selected home page launch specific pages previous session reopen gribble tabs restore back forward navigation history")
    addGroup(Panel.Downloads,"Saving files","default location destination folder ask every time remember conflict name mask")
    addGroup(Panel.Downloads,"Download queue","DownThemAll global domain limit retries pause notification sound URL details")
    addGroup(Panel.Downloads,"Network and battery","metered roaming mobile data wifi wi-fi charging battery power")
    addGroup(Panel.Downloads,"Torrents","magnet links file selection directory private v1 v2 peer limit upload bandwidth ratio seed resume verification")
    addGroup(Panel.Downloads,"Torrent connections","DHT LSD LAN discovery port PEX trackers protocol TCP IPv4 proxy")
    addGroup(Panel.Memory,"Background tabs","custom interval minutes hours pause sleep hidden hibernation discard cache inspect open tabs task manager cpu processes resident memory renderer")
    addGroup(Panel.Mouse,"Web context menu")
    addGroup(Panel.Privacy,"History and cookies","global privacy control gpc sell share tracking skip private third party accept isolation isolated storage session close all no history")
    addGroup(Panel.Privacy,"Automatic connections","services network weather filter list updates subscriptions")
    addGroup(Panel.Privacy,"Clear browsing data","download history recently closed tabs cookies site storage cached files delete time range hour today blocking log")
    addGroup(Panel.Permissions,"Site access","camera microphone location approximate ask block permissions autoplay video media audio")
    addGroup(Panel.Permissions,"Site exceptions","add edit forget saved address origin manual permission rules autoplay")
    addGroup(Panel.Permissions,"Websites","javascript site storage load images request desktop sites")
    addGroup(Panel.Permissions,"Scripts and styles","github file list youtube windowed fullscreen comic clankify everything edit run user script automatically")
    addGroup(Panel.Blocking,"Content blocking","network blocker ads trackers social widgets font facebook twitter linkedin scripts generic cosmetic filters csp reports security policy prefetch speculative connections")
    addGroup(Panel.Blocking,"Filter lists","subscriptions import local brave ublock easylist automatic updates source category")
    addGroup(Panel.Blocking,"Site exceptions","exempt hosts export trusted hostnames")
    addGroup(Panel.Blocking,"My filters","custom rules network cosmetic import export text file")
    addGroup(Panel.Blocking,"Dynamic rules","import export text file party source destination script frame image noop block allow")
    addGroup(Panel.Blocking,"Blocking log","request hosts clear gribble webview decisions")
    addGroup(Panel.Languages,"Website languages","preferred order accept language browser locale region device")
    addGroup(Panel.Languages,"Translation","translate target Google")
    addGroup(Panel.Feedback,"Feedback and diagnostics")
    addGroup(Panel.Feedback,"Crash review","local crashes reports freezes ANR retention")
    if (org.gribble.browser.BuildConfig.HAS_RENDERER) {
        addGroup(Panel.Advanced,"Gribble DNS","network server resolver host DNSSEC validation TLS UDP upstream port system custom")
        addGroup(Panel.Advanced,"Gribble disk cache","maximum disk cache size space storage HTTP MiB GiB")
    }
    addGroup(Panel.Advanced,"Developer tools","debug menu performance monitor cpu memory peak fps frame rate upload download bandwidth load time resources remote debugging console inspector native renderer preview gribble")
}
