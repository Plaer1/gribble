package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import android.widget.Toast
import org.gribble.browser.data.*

@Composable
internal fun SearchSettings(model: org.gribble.browser.model.BrowserModel, export: () -> Unit, manage: () -> Unit) {
    val prefs=model.settings
    val context = LocalContext.current
    val catalog = prefs.catalogProviders()
    val providers = catalog.filter { it.enabled }
    val options = providers.associate { it.key to "${it.name} · @${it.nickname}" }
    fun notifyError(failure: Throwable) = Toast.makeText(context,failure.message,Toast.LENGTH_LONG).show()
    Section("Search engines") {
        Choice(uiText("Default"),if (prefs.searchEngine.isEmpty()) "" else prefs.provider(prefs.searchEngine).key,mapOf("" to uiText("None")) + options) { prefs.searchEngine = it; prefs.lastEngine="" }
        Choice(uiText("No-history tabs"),prefs.privateSearch,mapOf("" to uiText("Use default")) + options) { prefs.privateSearch = it }
        Toggle(uiText("Search from address bar"),prefs.addressSearch) { prefs.addressSearch = it }
        Toggle(uiText("Open searches in a new tab"),prefs.newTabSearch) { prefs.newTabSearch = it }
        Toggle(uiText("Search selected text in the background"),prefs.searchSelectionInBackground,
            uiText("Use Search with… in Android’s text selection toolbar. Requires JavaScript.")) {
            prefs.searchSelectionInBackground = it
        }
        Toggle(uiText("Search field on New Tab"),prefs.searchDashboard) { prefs.searchDashboard = it }
        Toggle(uiText("Keep the last selected engine"),prefs.keepEngine,uiText("Remember the last @nickname or engine selected in regular tabs.")) {
            prefs.keepEngine=it
            if (!it) prefs.lastEngine=""
        }
        if (prefs.keepEngine && prefs.lastEngine.isNotBlank()) TextButton(onClick={prefs.lastEngine=""}) {
            Text(uiText("Forget last engine · %1", prefs.searchProvider(false).name))
        }
        Note(uiText("Use a nickname followed by a query, such as @wiki volcanoes."))
    }
    Section("Image search") {
        val engines = providers.filter { it.image != null }
        Choice(uiText("Image engine"),prefs.imageProvider()?.key.orEmpty(),
            mapOf("" to uiText("Off")) + engines.associate { it.key to it.name }) { prefs.imageEngine = it }
        if (engines.isEmpty()) Note(uiText("Add an image search URL under Manage search engines to enable this option."))
        else Note(uiText("On a web page, open the menu and choose Search image. Requires JavaScript. Review what will be sent before searching."))
        TextButton(onClick=manage) { Text(uiText("Manage search engines")) }
    }
    Section("Search field") {
        Toggle(uiText("Show a separate search field"),prefs.toolbarSearch) { prefs.toolbarSearch=it }
        if (prefs.toolbarSearch) Toggle(uiText("Show as a button"),prefs.searchAsButton,uiText("Tap the magnifier to expand the field.")) {
            prefs.searchAsButton=it
        }
        Toggle(uiText("Show engine icon"),prefs.showEngineIcon) { prefs.showEngineIcon=it }
        Toggle(uiText("Keep typed text after searching"),prefs.retainQuery,uiText("Regular search fields only, until Gribble closes.")) {
            prefs.retainQuery=it
            if (!it) model.retainedSearch=""
        }
    }
    Section("Suggestions") {
        Toggle(uiText("Direct site suggestions"),prefs.directSites,uiText("Match bookmark names and addresses on this device.")) { prefs.directSites=it }
        Note(uiText("Remote suggestions send text as you type to the selected engine. They stay off for no-history tabs and local shortcuts."))
        Toggle(uiText("Address field suggestions"),prefs.addressSuggestions) { prefs.addressSuggestions=it }
        Toggle(uiText("Search field suggestions"),prefs.fieldSuggestions,uiText("Also applies to dashboard search.")) { prefs.fieldSuggestions=it }
        Toggle(uiText("Require an engine nickname"),prefs.requireNickname,uiText("Only request suggestions after @nickname and a space.")) { prefs.requireNickname=it }
        Toggle(uiText("Show engine nicknames"),prefs.showNickname) { prefs.showNickname=it }
        Note(uiText("Available for ") + providers.filter { it.suggest.isNotBlank() }.joinToString { it.name })
    }
    Section("Local search shortcuts") {
        Note(uiText("Search this device without sending your query to a search engine."))
        for ((scope,alias) in prefs.localNames) key(scope) {
            Toggle(uiText("Search %1", scope),scope in prefs.enabledScopes) {
                when (scope) {
                    "bookmarks" -> prefs.bookmarkShortcut = it
                    "history" -> prefs.historyShortcut = it
                    "tabs" -> prefs.tabsShortcut = it
                }
            }
            Editor(uiText("Nickname for %1", scope),alias) { input ->
                val value = input.trim().lowercase().removePrefix("@")
                runCatching {
                    checkNickname(value)
                    require(value !in (prefs.localNames-scope).values && catalog.none { it.nickname == value }) {
                        uiText("That nickname is already in use.")
                    }
                    when (scope) {
                        "bookmarks" -> prefs.bookmarkAlias = value
                        "history" -> prefs.historyAlias = value
                        "tabs" -> prefs.tabsAlias = value
                    }
                }.onFailure(::notifyError)
            }
        }
    }
    Section("Manage search engines") {
        TextButton(onClick=export) { Text(uiText("Export custom search engines")) }
        Note(uiText("Includes saved custom engines, even hidden ones. Built-in engines and search history stay on this device."))
        var selected by remember { mutableStateOf("") }
        fun save(list: List<Provider>) {
            prefs.saveCatalog(list)
            selected = ""
        }
        Choice(uiText("Edit"),selected,mapOf("" to uiText("Add an engine")) + catalog.associate {
            it.key to if (it.enabled) it.name else uiText("%1 (hidden)", it.name)
        }) { selected = it }
        key(selected, prefs.searchCatalog) {
            val old = catalog.find { it.key == selected }
            var enabled by remember { mutableStateOf(old?.enabled ?: true) }
            Toggle(uiText("Enable engine"),enabled,uiText("Hidden engines are unavailable in search fields and shortcuts.")) { enabled=it }
            var name by remember { mutableStateOf(old?.name.orEmpty()) }
            var alias by remember { mutableStateOf(old?.nickname.orEmpty()) }
            var url by remember { mutableStateOf(old?.url.orEmpty()) }
            var post by remember { mutableStateOf(!old?.form.isNullOrBlank()) }
            var params by remember { mutableStateOf(old?.form?.ifBlank { null } ?: "q={{searchTerms}}") }
            var suggest by remember { mutableStateOf(old?.suggest.orEmpty()) }
            var format by remember { mutableStateOf(old?.format ?: "opensearch") }
            Field(uiText("Name"),name) { name=it }
            Field(uiText("Nickname"),alias) { alias=it }
            Choice(uiText("Method"),if (post) "post" else "get",mapOf("get" to "GET","post" to uiText("POST form"))) { post = it=="post" }
            Note(if (post) uiText("Use a fixed HTTPS URL. Enter one field per line, such as q={{searchTerms}}.") else uiText("Use %s for an encoded query or %S for raw text in an HTTPS URL."))
            Field(uiText("Search URL"),url) { url=it }
            if (post) Field(uiText("Form parameters"),params,multi=true) { params=it }
            Field(uiText("Suggestions URL (optional)"),suggest) { suggest=it }
            if (suggest.isNotBlank()) {
                Note(uiText("Use an HTTPS URL containing %s. When enabled, suggestions send typed text here."))
                Choice(uiText("Response format"),format,mapOf("opensearch" to "OpenSearch","phrases" to "DuckDuckGo")) { format=it }
            }
            var imageUrl by remember { mutableStateOf(old?.image?.url.orEmpty()) }
            var imagePost by remember { mutableStateOf(!old?.image?.form.isNullOrBlank()) }
            var imageFields by remember { mutableStateOf(old?.image?.form?.ifBlank { null } ?: "url={{imageUrl}}") }
            Field(uiText("Image search URL (optional)"),imageUrl) { imageUrl=it }
            if (imageUrl.isNotBlank()) {
                Choice(uiText("Image method"),if (imagePost) "post" else "get",mapOf("get" to "GET","post" to uiText("POST form"))) { imagePost=it=="post" }
                Note(uiText("Use {{imageUrl}} for the image address or {{imageDataBase64}} for PNG data. GET URLs are limited to 8 KiB. Use POST for larger uploads."))
                if (imagePost) Field(uiText("Image form parameters"),imageFields,multi=true) { imageFields=it }
            }
            val id = remember { old?.key ?: "custom:${java.util.UUID.randomUUID()}" }
            val image = if (imageUrl.isBlank()) null else ImageSearch(imageUrl.trim(),if (imagePost) imageFields.trim() else "")
            val next = Provider(id,name.trim(),alias.trim().lowercase().removePrefix("@"),url.trim(),
                if (post) params.trim() else "",suggest.trim(),format,enabled,image)
            val revised = if (old==null) catalog + next else catalog.map { if (it==old) next else it }
            val issue = runCatching {
                if (post) require(next.form.isNotEmpty()) { uiText("Enter form parameters.") }
                if (image!=null && imagePost) require(image.form.isNotEmpty()) { uiText("Enter image form parameters.") }
                next.validate()
                prefs.validateCatalog(revised)
            }.exceptionOrNull()
            if (issue!=null && (old!=null || name.isNotEmpty() || url.isNotEmpty() || alias.isNotEmpty() || image!=null)) {
                Text(issue.message ?: uiText("Check the engine fields."),color=MaterialTheme.colorScheme.error)
            } else if (issue==null) {
                Note(uiText("Search destination · %1", android.net.Uri.parse(next.url).host))
                if (image!=null) Note(uiText("Image destination · %1", image.origin))
            }
            Button(enabled=issue==null,onClick = {
                runCatching {
                    save(revised)
                    Toast.makeText(context,uiText("Saved @%1", next.nickname),Toast.LENGTH_SHORT).show()
                }.onFailure(::notifyError)
            }) { Text(uiText("Save engine")) }
            val original = prefs.builtins.find { it.key==selected }
            if (original != null) {
                TextButton(onClick={
                    runCatching { save(catalog.map { if (it==old) original else it }) }.onFailure(::notifyError)
                }) { Text(uiText("Restore %1", original.name)) }
            } else if (old != null) {
                val index = catalog.indexOf(old)
                Row {
                    for (step in listOf(-1,1)) {
                        val to = index + step
                        TextButton(enabled=to in prefs.builtins.size..catalog.lastIndex,onClick={
                            val rows = catalog.toMutableList()
                            java.util.Collections.swap(rows,index,to)
                            runCatching { prefs.saveCatalog(rows) }.onFailure(::notifyError)
                        }) { Text(if (step<0) uiText("Move up") else uiText("Move down")) }
                    }
                }
                var pending by remember { mutableStateOf(false) }
                TextButton(onClick={pending=true}) { Text(uiText("Remove engine")) }
                if (pending) AlertDialog(onDismissRequest={pending=false},title={Text(uiText("Remove %1?", old.name))},
                    text={Text(uiText("Any default using this engine will be reset."))},
                    confirmButton={TextButton(onClick={
                        pending=false
                        runCatching { save(catalog-old) }.onFailure(::notifyError)
                    }) { Text(uiText("Remove")) }},dismissButton={TextButton(onClick={pending=false}) { Text(uiText("Cancel")) }})
            }
        }
    }
}
