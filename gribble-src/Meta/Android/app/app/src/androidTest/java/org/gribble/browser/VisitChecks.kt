package org.gribble.browser

import android.content.Context
import org.gribble.browser.data.*

internal fun visitChecks(app: Context) {
    val store = LibraryStore(app)
    val now = System.currentTimeMillis()
    val origin = "https://visit.invalid"
    store.clearHistory()
    try {
        store.addHistory("Old", "$origin/expired", now - VISIT_WINDOW_MS - 1)
        store.addHistory("Boundary", "$origin/boundary", now - VISIT_WINDOW_MS)
        store.addHistory("First", "$origin/test", now - 5)
        store.addHistory("Second", "$origin/test", now - 4)
        store.addHistory("Latest", "https://VISIT.invalid:443/test#news", now - 3)
        store.addHistory("B", "$origin/b", now)
        store.addHistory("A", "$origin/a", now)
        val history = LibraryStore(app).history
        check(history.size == 6)
        check(mostVisited(history,emptyList(),true,now).isEmpty())
        val ranked = mostVisited(history,emptyList(),false,now)
        check(ranked.map { it.title } == listOf("Latest","A","B","Boundary"))
        check(ranked.first().url == "$origin/test")
        check(mostVisited(history,listOf(Favorite("Saved","$origin/test#other")),false,now) == ranked.drop(1))
        store.clearHistory(now - 3)
        check(LibraryStore(app).history.first().earlierVisits == listOf(now - 5))
        val rules = UserSettings(app).publicSuffixes
        fun site(host: String) = historySite("https://$host/path",rules)
        check(site("a.b.EXAMPLE.co.uk.:8888")=="example.co.uk")
        check(site("a.github.io")!=site("b.github.io"))
        check(site("a.b.ck")=="a.b.ck" && site("a.www.ck")=="www.ck")
        check(site("192.0.2.1")!="0.2.1" && site("192.0.2.1")!=site("193.0.2.1"))
        store.removeHistory(HistoryRemoval(rules).apply { add(store.history.first().url,false) })
        check(LibraryStore(app).history.none { it.url.contains("test") })
        repeat(15) { store.addHistory("Page $it","$origin/$it",now) }
        check(mostVisited(store.history,emptyList(),false,now).size == 10)
        store.addHistory("Sibling","https://other.visit.invalid/test",now)
        store.removeHistory(HistoryRemoval(rules).apply { add(origin,true) })
        check(LibraryStore(app).history.isEmpty())
        val legacy = """[{"id":1,"title":"Legacy","url":"$origin","visitedAtMs":$now}]"""
        app.getSharedPreferences("gribble_library",0).edit().putString("history",legacy).commit()
        check(mostVisited(LibraryStore(app).history,emptyList(),false,now).single().url == "$origin/")
    } finally { store.clearHistory() }
}
