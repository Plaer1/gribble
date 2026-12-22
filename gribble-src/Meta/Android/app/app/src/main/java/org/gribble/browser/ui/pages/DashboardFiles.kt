package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.data.*
import org.gribble.browser.model.BrowserModel
import java.util.UUID

@Composable
internal fun DashboardFiles(model: BrowserModel) {
    val prefs=model.settings
    val resolver=LocalContext.current.contentResolver
    val scope=rememberCoroutineScope()
    var pending by remember { mutableStateOf<DashboardImport?>(null) }
    var status by remember { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    val saveFile=rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri!=null) scope.launch {
            busy=true
            status=runCatching {
                val bytes=prefs.exportDashboard()
                withContext(Dispatchers.IO) {
                    requireNotNull(resolver.openOutputStream(uri,"wt")).use { it.write(bytes) }
                }
                uiText("Dashboard exported.")
            }.getOrElse { it.message ?: uiText("Could not export the dashboard.") }
            busy=false
        }
    }
    val loadFile=rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri!=null) scope.launch {
            busy=true
            status=""
            runCatching { withContext(Dispatchers.IO) {
                val bytes=requireNotNull(resolver.openInputStream(uri)).use { it.readNBytes(65537) }
                DashboardImport(bytes)
            } }.onSuccess { pending=it }.onFailure { status=it.message ?: uiText("Could not read the dashboard.") }
            busy=false
        }
    }
    Section("Dashboard files") {
        Note(uiText("Gribble version 3 files include regular notes, custom favorites, widget layout, weather location and basic background settings. Bookmarks and advanced effect controls stay on this device."))
        if (prefs.favoriteSource=="folder") Note(uiText("Android identifies folders by name. You may need to choose the folder again on desktop."))
        Row {
            TextButton(enabled=!busy,onClick={
                runCatching { prefs.exportDashboard() }
                    .onSuccess { saveFile.launch("gribble-dashboard.json") }
                    .onFailure { status=it.message ?: uiText("Check dashboard settings.") }
            }) { Text(uiText("Export")) }
            TextButton(enabled=!busy,onClick={loadFile.launch(arrayOf("application/json","text/plain"))}) { Text(uiText("Import")) }
        }
        if (status.isNotEmpty()) Text(status)
    }
    pending?.let { file ->
        var location by remember(file) { mutableStateOf(false) }
        AlertDialog(onDismissRequest={pending=null},title={Text(uiText("Replace dashboard?"))},text={
            Column(Modifier.verticalScroll(rememberScrollState()),verticalArrangement=Arrangement.spacedBy(8.dp)) {
                Text(uiText("Replaces the layout, regular notes, custom favorites, weather settings and basic background. Your bookmarks stay intact."))
                Text(uiText("%1 custom favorites · ", file.links.size)+(if (file.hasNotes) uiText("Includes notes") else uiText("Empty notes")))
                Text(uiText("Pattern · ")+file.pattern.removePrefix("clanker-").replace('-',' '))
                if (file.upgrades>0) Text(uiText("%1 HTTP links will use HTTPS.", file.upgrades))
                if (file.folder.isNotBlank()) Text(uiText("Check that folder “%1” exists in Android bookmarks.", file.folder))
                file.city?.let { city ->
                    Toggle(uiText("Use weather for %1", city),location,uiText("When visible, Weather sends this location to Open-Meteo.")) { location=it }
                }
            }
        },confirmButton={TextButton(onClick={
            file.applyTo(prefs,location)
            model.engine.refreshAppearance()
            pending=null
            status=uiText("Dashboard imported.")
        }) { Text(uiText("Replace")) }},dismissButton={TextButton(onClick={pending=null}) { Text(uiText("Cancel")) }})
    }
}

@Composable
internal fun FavoriteManager(model: BrowserModel) {
    val prefs=model.settings
    val links=remember(prefs.favoriteEntries,prefs.customFavorites) { prefs.customLinks() }
    var editing by remember { mutableStateOf<FavoriteLink?>(null) }
    var removing by remember { mutableStateOf<FavoriteLink?>(null) }
    var page by remember { mutableIntStateOf(0) }
    val start=page.coerceAtMost((links.size-1).coerceAtLeast(0)/10)*10
    TextButton(enabled=links.size<512,onClick={editing=FavoriteLink(UUID.randomUUID().toString(),"","")}) {
        Text(uiText("Add favorite"))
    }
    if (links.size>10) Row {
        TextButton(enabled=start>0,onClick={page=start/10-1}) { Text(uiText("Previous")) }
        TextButton(enabled=start+10<links.size,onClick={page=start/10+1}) { Text(uiText("Next")) }
        Text(uiText("%1–%2 of %3", start+1, minOf(start+10,links.size), links.size))
    }
    for (i in start until minOf(links.size,start+10)) key(links[i].id) {
        val item=links[i]
        HorizontalDivider()
        Text(item.title)
        Note(item.url)
        if (!item.valid()) Text(uiText("Edit this favorite before using it."),color=MaterialTheme.colorScheme.error)
        Row {
            TextButton(onClick={editing=item}) { Text(uiText("Edit")) }
            TextButton(onClick={removing=item}) { Text(uiText("Remove")) }
            for (offset in listOf(-1,1)) {
                val target=i+offset
                TextButton(enabled=target in links.indices,onClick={
                    prefs.saveLinks(links.toMutableList().apply { java.util.Collections.swap(this,i,target) })
                    page=target/10
                }) { Text(if (offset<0) uiText("Up") else uiText("Down")) }
            }
        }
    }
    editing?.let { entry ->
        val position=links.indexOfFirst { it.id==entry.id }
        var title by remember(entry) { mutableStateOf(entry.title) }
        var address by remember(entry) { mutableStateOf(entry.url) }
        val next=entry.copy(title=title.trim(),url=favoriteAddress(address).orEmpty())
        AlertDialog(onDismissRequest={editing=null},title={Text(if (position<0) uiText("Add favorite") else uiText("Edit favorite"))},text={
            Column(Modifier.verticalScroll(rememberScrollState()),verticalArrangement=Arrangement.spacedBy(8.dp)) {
                Field(uiText("Title"),title) { title=it }
                Field(uiText("Address"),address) { address=it }
                Note(uiText("Use a website or about:settings, about:bookmarks, about:history or about:help."))
                if (title.isNotBlank() && address.isNotBlank() && !next.valid()) Text(uiText("Check the address and title length."))
                if (next.valid() && address!=next.url) Text(next.url)
            }
        },confirmButton={TextButton(enabled=next.valid(),onClick={
            if (position<0) {
                prefs.saveLinks(links+next)
                page=links.size/10
            } else prefs.saveLinks(links.toMutableList().apply { set(position,next) })
            editing=null
        }) { Text(uiText("Save")) }},dismissButton={TextButton(onClick={editing=null}) { Text(uiText("Cancel")) }})
    }
    removing?.let { entry ->
        AlertDialog(onDismissRequest={removing=null},title={Text(uiText("Remove favorite?"))},text={Text(entry.title)},
            confirmButton={TextButton(onClick={prefs.saveLinks(links-entry);removing=null}) { Text(uiText("Remove")) }},
            dismissButton={TextButton(onClick={removing=null}) { Text(uiText("Cancel")) }})
    }
}
