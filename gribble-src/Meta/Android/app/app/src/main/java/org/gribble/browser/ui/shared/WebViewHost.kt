package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import android.view.ViewGroup
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.OpenInNew
import androidx.compose.ui.platform.LocalContext
import android.webkit.WebView
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.viewinterop.AndroidView
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

/**
 * Attaches the renderer owned by this tab to the current pane.
 */
@Composable
fun WebViewHost(
    model: BrowserModel,
    tabId: Int,
    modifier: Modifier = Modifier,
) {
    val chrome = Design.chrome()
    val pageLabel = stringResource(R.string.cd_page)
    if (tabId <= 0) {
        Box(
            modifier
                .fillMaxSize()
                .background(chrome.page)
                .semantics { contentDescription = pageLabel },
        )
        return
    }

    val context = LocalContext.current
    var origin by remember(tabId) { mutableStateOf<Offset?>(null) }
    var selection by remember(tabId) { mutableStateOf<SelectionActions?>(null) }
    var target by remember(tabId) { mutableStateOf("") }
    val tab = model.tabs.firstOrNull { it.id == tabId } ?: return
    if (tab.native) {
        model.engine.nativeTabs[tabId]?.let { NativeTabHost(model,it,tab,modifier) }
        return
    }
    NewPageFocus(model, tabId) { model.engine.webViewForTab(tabId)?.requestFocus() }
    val enabled = model.settings.radialMenu
    Box(modifier.fillMaxSize()) {
        model.engine.backdrop(tabId)?.let { scene ->
            Backdrop(model,Modifier.fillMaxSize(),scene.json,scene.dark)
        }
        AndroidView(
            modifier = Modifier.fillMaxSize().semantics { contentDescription = pageLabel },
            factory = { FrameHolder(it) },
            update = { holder ->
                val view = model.engine.webViewForTab(tabId)
                holder.onSelection = { mode, selected -> addSelectionSearch(context,mode,selected,model,tabId) }
                holder.suspendHidden = model.settings.suspendHidden
                holder.radialEnabled = enabled
                holder.attach(view)
                view?.setOnLongClickListener {
                    val hit = view.hitTestResult
                    val press = holder.pressTarget ?: holder.selection?.let {
                        if (it.bounds.contains(holder.down.x.toInt(), holder.down.y.toInt())) PressTarget.SELECTION else null
                    }
                    val image = hit.type == WebView.HitTestResult.IMAGE_TYPE ||
                        hit.type == WebView.HitTestResult.SRC_IMAGE_ANCHOR_TYPE
                    val selected = holder.selection?.takeIf { press == PressTarget.SELECTION && it.active }
                    if (!enabled || hit.type == WebView.HitTestResult.EDIT_TEXT_TYPE ||
                        (!image && (press == PressTarget.FIELD || press == PressTarget.TEXT ||
                            (press == null && hit.type == WebView.HitTestResult.UNKNOWN_TYPE)))) {
                        false
                    } else {
                        selection = selected
                        target = hit.extra.orEmpty().takeIf { it.startsWith("https://") || it.startsWith("http://") }.orEmpty()
                        origin = holder.down
                        true
                    }
                }
            },
            onRelease = { it.attach(null) },
        )
        LoadingWallpaper(model,tabId)
        if (tabId == model.activeTabId && model.pickingImage) ImagePicker(model,tab)
        if (tabId == model.activeTabId) model.picking?.let { mode ->
            ElementPicker(model,tab,mode)
        }
        origin?.let { point ->
            val url = target.ifEmpty { tab.url }
            val actions = buildList {
                if (target.isNotEmpty()) {
                    add(RadialAction(Icons.AutoMirrored.Filled.OpenInNew, "Open") { model.openLink(url, tab.isPrivate, tab.stackId, tab.id) })
                    add(RadialAction(Icons.Filled.ContentCopy, "Copy") {
                        context.getSystemService(android.content.ClipboardManager::class.java)
                            .setPrimaryClip(android.content.ClipData.newPlainText("URL", url))
                    })
                } else {
                    add(RadialAction(Icons.AutoMirrored.Filled.ArrowBack, "Back") { model.engine.back(tabId) })
                    add(RadialAction(Icons.Filled.Refresh, "Reload") { model.engine.reload(tabId) })
                }
                add(RadialAction(Icons.Filled.Bookmark, "Bookmark") {
                    model.library.addBookmark(if (url == tab.url) tab.title else url, url)
                    android.widget.Toast.makeText(context, uiText("Bookmarked"), android.widget.Toast.LENGTH_SHORT).show()
                })
                add(RadialAction(Icons.Filled.Share, "Share") {
                    val intent = android.content.Intent(android.content.Intent.ACTION_SEND)
                        .setType("text/plain").putExtra(android.content.Intent.EXTRA_TEXT, url)
                    context.startActivity(android.content.Intent.createChooser(intent, null))
                })
                add(RadialAction(Icons.Filled.Add, "New tab") { model.newTab(isPrivate = tab.isPrivate || model.privateSession) })
                add(RadialAction(Icons.Filled.Close, "Close tab") { model.closeTab(tabId) })
                if (target.isEmpty()) add(RadialAction(Icons.Filled.DarkMode, "Theme") {
                    if (tabId != model.activeTabId) model.selectTab(tabId)
                    model.showDarkSettings()
                })
                if (tabId == model.activeTabId) add(RadialAction(Icons.Filled.Search, "Find") { model.beginFind() })
            }
            val byName = actions.associateBy { it.label }
            val ordered = model.settings.visibleCommands(byName.keys.toList()).map(byName::getValue)
            val current = selection
            androidx.compose.runtime.DisposableEffect(current) {
                current?.mode?.hide(60_000)
                onDispose { if (current?.active == true) current.mode.hide(0) }
            }
            RadialMenu(point, ordered, model.settings, current) {
                origin = null
                selection = null
            }
        }
    }
}

/** FrameLayout that pins exactly one engine WebView to its bounds. */
private class FrameHolder(context: android.content.Context) :
    android.widget.FrameLayout(context) {

    var selection: SelectionActions? = null
    var radialEnabled = false
    var pressTarget: PressTarget? = null
    private var probe: Runnable? = null
    var onSelection: ((android.view.ActionMode, WebView) -> Unit)? = null

    override fun startActionModeForChild(child: android.view.View, callback: android.view.ActionMode.Callback,
        type: Int): android.view.ActionMode? {
        if (child !is WebView || child !== attached || type != android.view.ActionMode.TYPE_FLOATING)
            return super.startActionModeForChild(child,callback,type)
        val wrapped = object : android.view.ActionMode.Callback2() {
            override fun onCreateActionMode(mode: android.view.ActionMode, menu: android.view.Menu): Boolean {
                if (!callback.onCreateActionMode(mode,menu)) return false
                selection = SelectionActions(mode, callback, child)
                onSelection?.invoke(mode,child)
                return true
            }
            override fun onPrepareActionMode(mode: android.view.ActionMode, menu: android.view.Menu): Boolean {
                val changed = callback.onPrepareActionMode(mode,menu)
                val before = menu.size()
                onSelection?.invoke(mode,child)
                return changed || before != menu.size()
            }
            override fun onActionItemClicked(mode: android.view.ActionMode, item: android.view.MenuItem) =
                callback.onActionItemClicked(mode,item)
            override fun onDestroyActionMode(mode: android.view.ActionMode) {
                if (selection?.mode === mode) {
                    selection?.active = false
                    selection = null
                }
                callback.onDestroyActionMode(mode)
            }
            override fun onGetContentRect(mode: android.view.ActionMode, view: android.view.View, rect: android.graphics.Rect) {
                if (callback is android.view.ActionMode.Callback2) callback.onGetContentRect(mode,view,rect)
                else super.onGetContentRect(mode,view,rect)
                if (selection?.mode === mode) selection?.bounds?.set(rect)
            }
        }
        return super.startActionModeForChild(child,wrapped,type)
    }

    var suspendHidden = false
    var down = Offset.Zero
    override fun dispatchTouchEvent(event: android.view.MotionEvent): Boolean {
        when (event.actionMasked) {
            android.view.MotionEvent.ACTION_DOWN -> {
                cancelProbe()
                down = Offset(event.x, event.y)
                pressTarget = null
                val web = attached
                if (radialEnabled && web != null) {
                    val url = web.url
                    val task = object : Runnable {
                        override fun run() {
                            web.probePress(down) { hit ->
                                if (probe === this && attached === web && web.url == url) pressTarget = hit
                            }
                        }
                    }
                    probe = task
                    // Skip quick taps and scrolling. Leave time for WebView IPC.
                    postDelayed(task, minOf(150, android.view.ViewConfiguration.getLongPressTimeout() / 3).toLong())
                }
            }
            android.view.MotionEvent.ACTION_MOVE -> if (probe != null &&
                (Offset(event.x, event.y) - down).getDistance() > android.view.ViewConfiguration.get(context).scaledTouchSlop) cancelProbe()
            android.view.MotionEvent.ACTION_UP, android.view.MotionEvent.ACTION_CANCEL,
            android.view.MotionEvent.ACTION_POINTER_DOWN -> cancelProbe()
        }
        return super.dispatchTouchEvent(event)
    }

    private fun cancelProbe() {
        probe?.let { removeCallbacks(it) }
        probe = null
    }
    private var attached: WebView? = null

    fun attach(webView: WebView?) {
        if (attached === webView) {
            webView?.layoutParams = LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT,
            )
            return
        }
        cancelProbe()
        selection?.active = false
        selection = null
        attached?.let { if (it.parent === this) { it.setOnLongClickListener(null); removeView(it); if (suspendHidden) it.onPause() } }
        attached = webView
        if (webView != null) {
            webView.onResume()
            (webView.parent as? ViewGroup)?.removeView(webView)
            addView(
                webView,
                LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT,
                ),
            )
        }
    }
}
