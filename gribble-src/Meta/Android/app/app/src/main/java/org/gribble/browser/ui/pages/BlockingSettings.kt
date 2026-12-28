package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import org.gribble.browser.engine.*
import org.gribble.browser.BuildConfig
import org.gribble.browser.data.blockingHost
import org.gribble.browser.data.blockingSite
import org.gribble.browser.data.exemptSites
import org.gribble.browser.model.BrowserModel
import java.text.DateFormat
import java.util.Date

@Composable
internal fun BlockingSettings(model: BrowserModel, action: String?, consume: () -> Unit) {
    val prefs = model.settings
    val context = LocalContext.current
    val manager = model.filterLists
    val rows = remember(prefs.subscriptions) { FilterLists.saved(prefs.subscriptions) }
    val active = rows.count { it.enabled }
    fun update() = model.engine.updateViews()
    Section("Content blocking") {
        Toggle(uiText("Block ads and trackers"),model.contentBlocking,uiText("Gribble LibFetch filters page resources."),model::updateContentBlocking)
        Note(uiText("%1 blocked in regular WebView tabs this session", GribbleFilter.count.get()))
        val pages = model.engine.regularNativeTabs
        LaunchedEffect(pages) { pages.forEach { it.readBlockingCount() } }
        val counts = pages.mapNotNull { it.blocked }
        if (counts.isNotEmpty()) Note(uiText("%1 blocked in open Gribble tabs", counts.sum()))
        Toggle(uiText("Starter filters"),prefs.starterFilters,uiText("Bundled ad and tracker rules, including hidden ad slots")) { prefs.starterFilters=it; update() }
        Toggle(uiText("Block remote fonts"),prefs.blockFonts) { prefs.blockFonts=it; update() }
        Toggle(uiText("Block website scripts"),prefs.blockScripts,uiText("Blocks external script requests. Inline scripts can still run.")) { prefs.blockScripts=it; update() }
        if (BuildConfig.HAS_RENDERER) {
            Toggle(uiText("Block CSP reports"),prefs.blockCspReports,uiText("Gribble renderer only. Prevents sites from sending Content Security Policy reports.")) {
                prefs.blockCspReports=it; update()
            }
            Toggle(uiText("Block speculative connections and prefetch"),prefs.disablePrefetching,uiText("Gribble renderer only. Stops requests made in anticipation of navigation.")) {
                prefs.disablePrefetching=it; update()
            }
            if (pages.any { it.applyingFilters }) Note(uiText("Applying filters in Gribble tabs…"))
        }
        Toggle(uiText("Block Facebook widgets"),prefs.blockFacebook) { prefs.blockFacebook=it; update() }
        Toggle(uiText("Block X widgets"),prefs.blockTwitter) { prefs.blockTwitter=it; update() }
        Toggle(uiText("Block LinkedIn widgets"),prefs.blockLinkedIn) { prefs.blockLinkedIn=it; update() }
        Toggle(uiText("Use cosmetic filters"),prefs.cosmeticFilters,uiText("Hide matching elements as pages change using lists and My filters. Regular WebView tabs need JavaScript enabled.")) {
            prefs.cosmeticFilters=it; update()
        }
        if (prefs.cosmeticFilters) Toggle(uiText("Ignore generic cosmetic filters"),prefs.ignoreGeneric) {
            prefs.ignoreGeneric=it; update()
        }
        Note(uiText("Reload open pages to apply network changes."))
    }
    Section("Filter lists") {
        var catalog by remember { mutableStateOf(false) }
        var removing by remember { mutableStateOf<Subscription?>(null) }
        val file = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri!=null) manager.importFile(uri)
        }
        Note(uiText("%1 of %2 lists active · %3 KB stored", active, rows.size, rows.sumOf { it.size }/1024))
        val compiling by GribbleFilter.compiling.collectAsState()
        val failure by GribbleFilter.failure.collectAsState()
        if (manager.busy || compiling) LinearProgressIndicator(Modifier.fillMaxWidth())
        if (manager.status.isNotBlank()) Note(manager.status)
        if (failure.isNotEmpty()) Text(failure,color=MaterialTheme.colorScheme.error)
        Button(enabled=!manager.busy,onClick={catalog=true}) { Text(uiText("Browse filter lists")) }
        TextButton(enabled=!manager.busy,onClick={file.launch(arrayOf("text/*","application/octet-stream"))}) { Text(uiText("Import local list…")) }
        Note(uiText("Plain text only. Up to 8 MB per file and 24 MB in total. Scriptlets are not executed."))
        Toggle(uiText("Automatic filter updates"),prefs.autoFilters,if (prefs.automaticConnections) uiText("Check each enabled list daily while browsing.")
            else uiText("Paused in Privacy and security. Manual updates are available.")) { prefs.autoFilters=it }
        if (prefs.needsDefaultFilters || rows.any { it.source.urls.isNotEmpty() && it.enabled })
            TextButton(enabled=!manager.busy,onClick={manager.refresh()}) { Text(if (prefs.needsDefaultFilters) uiText("Download recommended lists") else uiText("Update enabled lists")) }
        for (entry in rows) key(entry.id) {
            HorizontalDivider()
            Toggle(entry.source.title,entry.enabled,
                uiText("%1 · %2 KB · %3", entry.source.owners.joinToString(), entry.size/1024, DateFormat.getDateInstance().format(Date(entry.updated)))) {
                manager.enable(entry,it)
            }
            Row {
                if (entry.source.urls.isNotEmpty()) TextButton(enabled=!manager.busy,onClick={manager.refresh(entry.source)}) { Text(uiText("Refresh")) }
                TextButton(enabled=!manager.busy,onClick={removing=entry}) { Text(uiText("Remove")) }
            }
        }
        removing?.let { row ->
            AlertDialog(onDismissRequest={removing=null},title={Text(uiText("Remove %1?", row.source.title))},
                text={Text(uiText("Delete the browser’s copy of this filter list."))},
                confirmButton={TextButton(onClick={manager.remove(row); removing=null}) { Text(uiText("Remove")) }},
                dismissButton={TextButton(onClick={removing=null}) { Text(uiText("Cancel")) }})
        }
        if (catalog) CatalogPicker(rows,{catalog=false}) { source -> catalog=false; manager.refresh(source) }
    }
    Section("Site exceptions") {
        Note(uiText("Exceptions apply to one exact host in both engines. Add each subdomain separately."))
        val page = model.activeTab
        val host = page?.let { blockingSite(it.url) }
        if (host != null && page != null && !page.isPrivate) {
            Toggle(uiText("Exempt %1", host),host in prefs.exemptSites()) {
                model.setSiteBlocking(page.id,host,!it)
            }
        }
        RuleEditor(RuleFile.Hosts,uiText("Exempt sites, one host per line"),prefs.blockerExceptions,action,consume) { input ->
            val hosts = input.lines().filter { it.isNotBlank() }.map(::blockingHost)
            if (null in hosts)
                android.widget.Toast.makeText(context,uiText("Enter hostnames such as example.org"),android.widget.Toast.LENGTH_LONG).show()
            else { prefs.blockerExceptions=hosts.distinct().joinToString("\n"); update() }
        }
    }
    Section("My filters") {
        Toggle(uiText("Use my filters"),prefs.useMyFilters) { prefs.useMyFilters=it; update() }
        Note(uiText("One rule per line. Use ||ads.example.org^ for requests or example.org##.banner for page elements."))
        RuleEditor(RuleFile.Filters,uiText("Custom filters"),prefs.filterRules,action,consume) {
            if (it.length>65536) android.widget.Toast.makeText(context,uiText("Import large rule sets as local lists."),android.widget.Toast.LENGTH_LONG).show()
            else { prefs.filterRules=it; update() }
        }
    }
    Section("Dynamic rules") {
        Note(uiText("Enter one rule per line with site, destination, request type and action."))
        Note(uiText("Example · example.org * 3p-script block"))
        Note(uiText("Types include *, 3p, 1p-script, 3p-script, 3p-frame and image. A named destination requires *. WebView does not expose inline scripts or WebSocket requests here."))
        Note(uiText("Use block or allow to override list matches, or noop to leave the decision to the lists. Site exceptions still take precedence."))
        RuleEditor(RuleFile.Dynamic,uiText("Dynamic rules"),prefs.dynamicRules,action,consume) { rules ->
            DynamicRules(rules) { prefs.publicSuffixes }
            prefs.dynamicRules = rules
            update()
        }
    }
    BlockingLog(model)
}

@Composable
private fun BlockingLog(model: BrowserModel) {
    val prefs = model.settings
    val native = model.engine.regularNativeTabs
    Section("Blocking log") {
        var web by remember { mutableStateOf(GribbleFilter.snapshot()) }
        Toggle(uiText("Log page requests"),prefs.filterLog,
            uiText("Keep the latest 200 requests for WebView and 200 per Gribble tab in memory. Excludes no-history tabs, URL paths and queries. Closing a Gribble tab clears its entries.")) {
            prefs.filterLog = it
            model.engine.updateViews()
            web = GribbleFilter.snapshot()
        }
        if (prefs.filterLog) {
            val ready = native.filter { it.ready }
            LaunchedEffect(ready) {
                ready.forEach { it.refreshLog() }
            }
            var query by remember { mutableStateOf("") }
            var source by remember(native) { mutableStateOf("All") }
            if (native.isNotEmpty()) {
                Choice(uiText("Show requests from"),source,listOf("All","Gribble","WebView").associateWith { uiText(it) }) { source = it }
                if (native.any { it.log.busy }) LinearProgressIndicator(Modifier.fillMaxWidth())
                if (native.any { it.log.failed }) Note(uiText("Could not read the Gribble log. Tap Refresh to retry."))
                val dropped = native.sumOf { it.log.dropped }
                if (dropped > 0) Note(uiText("Gribble skipped %1 requests during capture.", dropped))
            }
            Field(uiText("Filter by host, type or decision"),query) { query=it }
            Row {
                TextButton(onClick={
                    web = GribbleFilter.snapshot()
                    native.forEach { it.refreshLog(); it.readBlockingCount() }
                }) { Text(uiText("Refresh")) }
                TextButton(onClick={
                    GribbleFilter.clear()
                    web = emptyList()
                    native.forEach { it.clearLog() }
                }) { Text(if (native.isEmpty()) uiText("Clear") else uiText("Clear all logs")) }
            }
            val rows = native.flatMap { it.log.rows }
            val matches = remember(web,rows,query,source) {
                val all = web.map { "WebView" to it } + rows.map { "Gribble" to it }
                all.filter { (engine,item) ->
                    (source == "All" || engine == source) &&
                        "${item.site} ${item.destination} ${item.kind} ${item.decision} ${uiText(item.decision)}".contains(query,true)
                }.sortedByDescending { it.second.timeMs }
            }
            if (matches.isEmpty() && native.none { it.log.busy }) Note(uiText("No matching requests"))
            else LazyColumn(Modifier.fillMaxWidth().heightIn(max=360.dp)) {
                items(matches) { (engine,entry) ->
                    Text("${uiText(entry.decision)} · ${entry.kind} · $engine")
                    Note(if (entry.site.isBlank()) entry.destination else "${entry.site} → ${entry.destination}")
                    HorizontalDivider(Modifier.padding(vertical=8.dp))
                }
            }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun CatalogPicker(rows: List<Subscription>, close: () -> Unit, install: (FilterSource) -> Unit) {
    val context = LocalContext.current
    val entries = remember { FilterLists.catalog(context) }
    var group by remember { mutableStateOf("") }
    var owner by remember { mutableStateOf("") }
    var query by remember { mutableStateOf("") }
    var selected by remember { mutableStateOf<FilterSource?>(null) }
    val matches = entries.filter { (group=="" || it.group==group) && (owner=="" || owner in it.owners) &&
        (it.title.contains(query,true) || it.urls.any { u -> u.contains(query,true) }) }
    ModalBottomSheet(onDismissRequest=close,containerColor=MaterialTheme.colorScheme.surface,sheetState=rememberModalBottomSheetState(skipPartiallyExpanded=true)) {
        Column(Modifier.padding(horizontal=16.dp).fillMaxHeight(.93f).imePadding()) {
            Field(uiText("Search %1 lists", entries.size),query) { query=it }
            Choice(uiText("Category"),group,mapOf("" to uiText("All")) + entries.map { it.group }.distinct().sorted().associateWith { uiText(it) }) { group=it }
            Choice(uiText("Source"),owner,mapOf("" to uiText("All"),"Brave" to "Brave","uBO" to uiText("uBlock Origin"))) { owner=it }
            Note(uiText("%1 results", matches.size))
            LazyColumn(Modifier.weight(1f)) {
                items(matches) { source ->
                    ListItem(headlineContent={Text(source.title)},supportingContent={
                        Text("${uiText(source.group)} · ${source.owners.joinToString()} · ${Uri.parse(source.urls.first()).host}")
                    },trailingContent={
                        val installed = rows.any { row -> row.source.urls.any { it in source.urls } }
                        TextButton(enabled=!installed,onClick={selected=source}) { Text(if(installed) uiText("Added") else uiText("Add")) }
                    })
                }
            }
        }
    }
    selected?.let { source ->
        AlertDialog(onDismissRequest={selected=null},title={Text(uiText("Subscribe to %1?", source.title))},
            text={Text(uiText("Download rules from %1. These rules can block requests and hide elements across websites.", source.urls.map { Uri.parse(it).host }.distinct().joinToString()))},
            confirmButton={TextButton(onClick={install(source)}) { Text(uiText("Subscribe")) }},
            dismissButton={TextButton(onClick={selected=null}) { Text(uiText("Cancel")) }})
    }
}
