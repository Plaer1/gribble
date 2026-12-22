package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Image
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.unit.dp
import org.gribble.browser.data.imageProvider
import org.gribble.browser.engine.*
import org.gribble.browser.model.BrowserModel
import kotlinx.coroutines.*

@Composable
internal fun ImagePicker(model: BrowserModel, tab: GribbleEngineBox.Tab) {
    val view = model.engine.webViewForTab(tab.id) ?: return
    val provider = model.settings.imageProvider() ?: return
    val action = provider.image ?: return
    val scope = rememberCoroutineScope()
    var ticket by remember { mutableIntStateOf(0) }
    var image by remember { mutableStateOf<PageImage?>(null) }
    var message by remember { mutableStateOf(uiText("Tap an image to review. Drag to scroll.")) }
    var busy by remember { mutableStateOf(false) }
    fun dismiss() { ticket++; model.pickingImage = false }
    fun current() = model.pickingImage && model.activeTabId==tab.id && model.activeTab?.url==tab.url &&
        model.engine.webViewForTab(tab.id)===view && view.url==tab.url && view.settings.javaScriptEnabled &&
        model.settings.imageProvider()==provider
    DisposableEffect(view) { onDispose { dismiss() } }
    BackHandler { dismiss() }
    Box(Modifier.fillMaxSize()) {
        Box(Modifier.matchParentSize().pointerInput(view) {
            detectDragGestures { change, delta ->
                change.consume()
                view.scrollBy(-delta.x.toInt(),-delta.y.toInt())
            }
        }.pointerInput(view) {
            detectTapGestures { point ->
                if (!current()) return@detectTapGestures dismiss()
                val request = ++ticket
                message = uiText("Checking image…")
                imageAt(view,tab.url,point.x/size.width,point.y/size.height,action.needsPixels) { result ->
                    if (ticket==request && current()) result.fold({ image=it },{ message=it.message ?: uiText("Choose another image.") })
                }
            }
        })
        if (image==null) Surface(Modifier.align(Alignment.BottomCenter).padding(8.dp).fillMaxWidth(),shape=MaterialTheme.shapes.large) {
            Row(Modifier.padding(12.dp),verticalAlignment=Alignment.CenterVertically) {
                Text(message,Modifier.weight(1f))
                TextButton(onClick=::dismiss) { Text(uiText("Cancel")) }
            }
        }
    }
    image?.let { selected ->
        var preview by remember(selected) { mutableStateOf<android.graphics.Bitmap?>(null) }
        LaunchedEffect(selected) {
            val bytes = selected.png ?: return@LaunchedEffect
            val decoded = withContext(Dispatchers.Default) { runCatching { imageThumbnail(bytes) } }
            decoded.onSuccess { preview=it }.onFailure {
                image=null
                message=it.message ?: uiText("Choose a different image.")
            }
        }
        AlertDialog(onDismissRequest={ if (!busy) dismiss() },title={Text(uiText("Search with %1?", provider.name))},text={
            Column(Modifier.verticalScroll(rememberScrollState()),verticalArrangement=Arrangement.spacedBy(8.dp)) {
                preview?.let { Image(it.asImageBitmap(),uiText("Image to send"),Modifier.fillMaxWidth().height(140.dp)) }
                Text(uiText("Send to %1", action.origin))
                Text(if (action.needsAddress) uiText("Full image address") else uiText("Image from %1", httpsOrigin(selected.address)))
                if (action.needsAddress) Text(selected.address)
                selected.png?.let { Text(uiText("PNG image · %1 bytes", it.size)) }
                if (action.form.isBlank()) Text(uiText("GET includes this data in the result URL."))
                if (tab.isPrivate) Text(uiText("The search opens in a no-history tab. The provider still receives this information."))
            }
        },dismissButton={TextButton(enabled=!busy,onClick=::dismiss) { Text(uiText("Cancel")) }},
            confirmButton={Button(enabled=!busy && (selected.png==null || preview!=null),onClick={
                if (!current()) return@Button dismiss()
                busy=true
                scope.launch {
                    val result = withContext(Dispatchers.Default) {
                        runCatching { action.request(selected.address,selected.png) }
                    }
                    busy=false
                    if (!current()) return@launch dismiss()
                    result.onSuccess {
                        dismiss()
                        model.searchSelection(tab.id,it,background=false)
                    }.onFailure {
                        image=null
                        message=it.message ?: uiText("Could not prepare the image search.")
                    }
                }
            }) { Text(uiText("Search")) }})
    }
}
