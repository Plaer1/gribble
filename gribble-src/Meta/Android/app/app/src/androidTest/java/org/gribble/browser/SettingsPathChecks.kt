package org.gribble.browser

import org.gribble.browser.ui.pages.*

internal fun settingsPathChecks(patterns: List<org.json.JSONObject>) {
    val links=searchableSections(patterns,true)
    check(links.ranked("image search").first().title=="Image search")
    check(links.ranked("dark reader").first().title=="Dark Reader")
    check(links.ranked("site exceptions").take(2).map { it.panel }==listOf(Panel.Permissions,Panel.Blocking))
    check(links.ranked("sepia").single().title=="Light and color")
    check(links.ranked("matrix rain").single().pattern=="clanker-matrix-rain")
    for (pattern in patterns.filter { it.getString("key") != "none" }) {
        check(links.ranked(pattern.getString("title")).first().pattern == pattern.getString("key"))
    }
    check(links.ranked("grid density").any { it.pattern=="clanker-routefield" })
    check(links.ranked("preview matrix rain background").single().pattern == "clanker-matrix-rain")
    check(links.ranked("browser background").none { it.pattern!=null })
    check(links.distinctBy { it.panel to it.title }.size==links.size)
    val path=SettingsPath(SettingsEntry(Panel.Background,"Website background",scrollY=470,positioned=true))
    path.open(Panel.Dark)
    path.search()
    path.current.type("dark")
    path.open(Panel.Dark,"Light and color")
    path.open(Panel.Dark,"Light and color")
    val restored = SettingsPath.restore(path.snapshot())
    check(restored.current.title=="Light and color" && restored.back())
    check(restored.current.query=="dark" && restored.back())
    check(restored.current.panel==Panel.Dark && restored.current.query==null && restored.back())
    check(restored.current.scroll.value==470 && restored.current.destination.positioned)
    check(!restored.back())
    val results=SettingsPath(SettingsEntry(Panel.Search,query="site",resultIndex=3,resultOffset=12))
    val entry=SettingsPath.restore(results.snapshot()).current
    check(entry.results.firstVisibleItemIndex==3 && entry.results.firstVisibleItemScrollOffset==12)
    entry.type("image")
    check(entry.results.firstVisibleItemIndex==0)
    val history=SettingsPath(SettingsEntry(Panel.Overview))
    repeat(60) { history.open(if (it%2==0) Panel.Tabs else Panel.Memory) }
    repeat(23) { check(history.back()) }
    check(!history.back() && history.current.panel==Panel.Overview)
}
