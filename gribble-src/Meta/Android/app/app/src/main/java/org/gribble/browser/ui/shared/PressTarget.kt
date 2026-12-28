package org.gribble.browser.ui.shared

import android.content.ComponentName
import android.content.Intent
import android.content.pm.PackageManager
import android.view.ActionMode
import android.view.Menu
import android.webkit.WebView
import androidx.compose.ui.geometry.Offset

internal enum class PressTarget { PAGE, TEXT, SELECTION, FIELD, SITE_MENU }

// WebView reports UNKNOWN_TYPE for both words and margins. Test actual glyph
// rectangles, since caretRangeFromPoint also returns the nearest word in a gap.
// Only the classification crosses into the app, never the selected text.
internal fun WebView.probePress(point: Offset, result: (PressTarget) -> Unit) {
    if (!settings.javaScriptEnabled || width <= 0) return
    val script = """(() => {
      const viewport = window.visualViewport;
      const scale = (viewport ? viewport.width : innerWidth) / $width;
      const x = ${point.x} * scale + (viewport?.offsetLeft || 0);
      const y = ${point.y} * scale + (viewport?.offsetTop || 0);
      const el = document.elementFromPoint(x, y);
      if (!el) return 'PAGE';
      if (el.isContentEditable || el.closest('textarea,input,iframe')) return 'FIELD';
      if (document.documentElement.hasAttribute('data-openclank-custom-context-menu') &&
          el.closest('[data-copal-context-object]') && !el.closest('[data-openclank-native-context-menu]'))
          return 'SITE_MENU';
      if (el.closest('img,video,canvas,picture')) return 'PAGE';
      const contains = range => {
        for (const r of range.getClientRects())
          if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return true;
        return false;
      };
      const selection = window.getSelection();
      if (selection && !selection.isCollapsed && selection.rangeCount &&
          contains(selection.getRangeAt(0))) return 'SELECTION';
      if (getComputedStyle(el).userSelect === 'none') return 'PAGE';
      const range = document.caretRangeFromPoint(x, y);
      const node = range?.startContainer;
      if (node?.nodeType !== 3 || !el.contains(node)) return 'PAGE';
      const offset = range.startOffset;
      for (const i of [offset, offset - 1]) {
        if (i < 0 || i >= node.length || !node.data[i].trim()) continue;
        range.setStart(node, i);
        range.setEnd(node, i + 1);
        if (contains(range)) return 'TEXT';
      }
      return 'PAGE';
    })()"""
    evaluateJavascript(script) { value ->
        PressTarget.entries.firstOrNull { value == "\"${it.name}\"" }?.let(result)
    }
}

// Keep Android's original callbacks, including provider actions added after
// selection. A menu item can have its own listener (e.g. Gribble Search).
internal class SelectionActions(val mode: ActionMode, private val callback: ActionMode.Callback, private val web: WebView) {
    private val address = web.url
    val bounds = android.graphics.Rect()
    private fun current() = active && web.isAttachedToWindow && web.url == address
    var active = true
    fun entries(): List<Pair<String, () -> Unit>> = buildList {
        val included = mutableSetOf<ComponentName>()
        fun collect(menu: Menu, prefix: String) {
            for (i in 0 until menu.size()) {
                val item = menu.getItem(i)
                if (!item.isVisible || !item.isEnabled) continue
                val title = prefix + (item.title ?: item.titleCondensed ?: item.contentDescription ?: continue)
                item.intent?.component?.let { included.add(it) }
                val children = item.subMenu
                if (children != null && children.hasVisibleItems()) collect(children, "$title › ")
                else add(title to {
                    if (current() && item.isEnabled && item.isVisible && (0 until menu.size()).any { menu.getItem(it) === item }) {
                        // PROCESS_TEXT providers can share an ID. Never dispatch
                        // to the first provider when the user picked another.
                        if (mode.menu.findItem(item.itemId) === item)
                            mode.menu.performIdentifierAction(item.itemId, Menu.FLAG_PERFORM_NO_CLOSE)
                        else callback.onActionItemClicked(mode, item)
                    }
                    Unit
                })
            }
        }
        if (!current()) return@buildList
        collect(mode.menu, "")
        // Some WebView versions omit third-party PROCESS_TEXT actions.
        // Resolve only when the user opens the submenu. Never send a preview
        // to providers or dispatch through an implicit intent.
        if (!web.settings.javaScriptEnabled) return@buildList
        val pm = web.context.packageManager
        val request = Intent(Intent.ACTION_PROCESS_TEXT).setType("text/plain")
        for (provider in pm.queryIntentActivities(request, PackageManager.MATCH_DEFAULT_ONLY)) {
            val info = provider.activityInfo
            val component = ComponentName(info.packageName, info.name)
            if (!info.exported || !included.add(component)) continue
            if (info.permission != null && web.context.checkSelfPermission(info.permission) != PackageManager.PERMISSION_GRANTED) continue
            val title = provider.loadLabel(pm).toString()
            if (any { it.first == title }) continue
            add(title to {
                if (current()) web.evaluateJavascript("window.getSelection().toString().slice(0, 100001)") { json ->
                    val text = runCatching { org.json.JSONTokener(json).nextValue() as? String }.getOrNull()
                    if (!current() || text.isNullOrBlank()) return@evaluateJavascript
                    if (text.length > 100000) {
                        android.widget.Toast.makeText(web.context, org.gribble.browser.uiText("Selection is too long to share."), android.widget.Toast.LENGTH_SHORT).show()
                        return@evaluateJavascript
                    }
                    val intent = Intent(request).setComponent(component)
                        .putExtra(Intent.EXTRA_PROCESS_TEXT_READONLY, true)
                        .putExtra(Intent.EXTRA_PROCESS_TEXT, text)
                    try {
                        web.context.startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                    } catch (_: android.content.ActivityNotFoundException) {
                        mode.invalidate()
                    } catch (_: SecurityException) {
                        mode.invalidate()
                    }
                }
                Unit
            })
        }
    }
}
