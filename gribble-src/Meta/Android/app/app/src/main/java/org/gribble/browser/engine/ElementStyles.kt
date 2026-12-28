package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.content.Context
import android.webkit.WebView
import org.gribble.browser.data.UserSettings
import org.json.JSONArray
import org.json.JSONObject
import java.net.URI

internal enum class ElementMode(val key: String, private val english: String) {
    Background("background","Background picker"), Invert("invert","Dark mode picker"),
    Block("block","Block element"), Zap("zap","Hide until reload");

    val label: String get() = uiText(english)

    val isStyle get() = this == Background || this == Invert
}

internal data class ElementRule(val mode: ElementMode, val selector: String) {
    init {
        // Only admit the simple compound selectors produced by selectorFor.
        require(selector.length in 1..1024 && selector.split(" > ").let { parts ->
            parts.size <= 5 && parts.all { part ->
                if (part.startsWith('#')) identifier.matches(part.drop(1))
                else part.split('.').let { it.size in 1..4 && it.all(identifier::matches) }
            }
        }) { uiText("Choose an element with a simpler selector.") }
    }
    companion object { private val identifier = Regex("[A-Za-z_-][A-Za-z0-9_-]*") }
}

internal fun elementHost(url: String, privateTab: Boolean): String? =
    if (privateTab) null else httpsOrigin(url)?.let { URI(it).host.lowercase() }

internal fun UserSettings.rulesFor(host: String): List<ElementRule> {
    return JSONObject(elementStyles).hostRules(host)
}

private fun JSONObject.hostRules(host: String): List<ElementRule> {
    val rows = optJSONArray(host) ?: return emptyList()
    return List(rows.length()) { i ->
        val item = rows.getJSONObject(i)
        ElementRule(ElementMode.valueOf(item.getString("mode")).also { require(it.isStyle) },item.getString("selector"))
    }
}

internal fun UserSettings.writeNativeElements(content: JSONObject, rules: String = elementStyles) {
    val saved = JSONObject(rules)
    val backgrounds = JSONObject()
    val inversions = JSONObject()
    for (host in saved.keys()) {
        require(elementHost("https://$host",false) == host)
        for (rule in saved.hostRules(host)) {
            val target = if (rule.mode == ElementMode.Background) backgrounds else inversions
            val list = target.optJSONArray(host) ?: JSONArray().also { target.put(host,it) }
            list.put(rule.selector)
        }
    }
    content.put("elementBackgroundSelectorsPerHost",backgrounds)
        .put("elementInvertSelectorsPerHost",inversions)
}

internal fun UserSettings.resetElementStyles(host: String) {
    require(elementHost("https://$host",false)==host)
    elementStyles = JSONObject(elementStyles).apply { remove(host) }.toString()
}

internal fun UserSettings.elementDraft(host: String, rule: ElementRule, add: Boolean): String {
    require(rule.mode.isStyle && elementHost("https://$host",false)==host)
    val root = JSONObject(elementStyles)
    val old = rulesFor(host)
    val rules = if (add) (old + rule).distinct() else old - rule
    if (rules.isEmpty()) root.remove(host)
    else root.put(host,JSONArray(rules.map { JSONObject().put("mode",it.mode.name).put("selector",it.selector) }))
    val next = root.toString()
    require(rules.size<=128 && next.toByteArray().size<=524288) { uiText("Remove an existing element style before adding another.") }
    return next
}

internal fun UserSettings.changeRule(host: String, rule: ElementRule, add: Boolean) {
    elementStyles = elementDraft(host,rule,add)
}

internal data class ElementMatch(val rule: ElementRule, val count: Int)

internal object ElementStyles {
    fun css(context: Context, rules: List<ElementRule>): String {
        if (rules.isEmpty()) return ""
        val style = JSONObject(SceneAssets.read(context,"element-styles.json"))
        val media = style.getString("media")
        return buildString {
            for (mode in ElementMode.entries.filter { it.isStyle }) {
                val selectors = rules.filter { it.mode == mode }.map { it.selector }
                if (selectors.isEmpty()) continue
                val declarations = style.getString(mode.key)
                appendLine("${selectors.joinToString(", ")} { $declarations }")
                if (mode == ElementMode.Invert) for (s in selectors) {
                    appendLine(":is($s) $media:not(:is($s) $media *) { $declarations }")
                }
            }
        }
    }

    fun apply(view: WebView, url: String, rules: List<ElementRule>, preview: Boolean = false, outlineOnly: Boolean = false) {
        val id = if (preview) "data-gribble-preview" else "data-gribble-elements"
        val text = if (preview && rules.singleOrNull()?.mode == ElementMode.Block)
            "${rules.single().selector} { outline: 3px solid #d93025 !important; outline-offset: -3px !important; }"
        else (if (outlineOnly) "" else css(view.context,rules)) + if (preview && rules.isNotEmpty())
            "${rules.single().selector} { outline: 2px solid #3985ff !important; outline-offset: -2px !important; }" else ""
        view.evaluateJavascript("""
            (() => {
                if (location.href !== ${JSONObject.quote(url)}) return;
                document.querySelector('style[$id]')?.remove();
                const css = ${JSONObject.quote(text)};
                if (!css) return;
                const style = document.createElement("style");
                style.setAttribute("$id","");
                style.textContent = css;
                (document.head || document.documentElement).append(style);
            })()
        """.trimIndent(),null)
    }

    // A second stylesheet cannot undo an existing rule. Preview the whole draft
    // in the ordinary site sheet and keep only the selection outline separate.
    fun preview(view: WebView, url: String, saved: List<ElementRule>, choice: ElementRule?) {
        val draft = when {
            choice == null -> saved
            choice in saved -> saved - choice
            else -> saved + choice
        }
        apply(view,url,draft)
        apply(view,url,listOfNotNull(choice),true,outlineOnly = true)
    }

    // Keep nodes in place so undo restores form values, handlers and original display priority.
    fun zap(view: WebView, url: String, key: String, x: Float, y: Float, changed: (Boolean) -> Unit) {
        view.evaluateJavascript("""
            (() => {
                if (location.href !== ${JSONObject.quote(url)}) return false;
                const v = window.visualViewport;
                const el = document.elementFromPoint(v.offsetLeft + $x*v.width, v.offsetTop + $y*v.height);
                if (!el?.style || el === document.documentElement || el === document.body) return false;
                const stack = document[${JSONObject.quote(key)}] ??= [];
                stack.push([el, el.style.display, el.style.getPropertyPriority("display")]);
                el.style.setProperty("display", "none", "important");
                return true;
            })()
        """.trimIndent()) { changed(it == "true") }
    }

    fun undoZap(view: WebView, url: String, key: String) {
        view.evaluateJavascript("""
            (() => {
                if (location.href !== ${JSONObject.quote(url)}) return;
                const previous = document[${JSONObject.quote(key)}]?.pop();
                if (previous) previous[0].style.setProperty("display", previous[1], previous[2]);
            })()
        """.trimIndent(),null)
    }

    fun finishZap(view: WebView, key: String) {
        view.evaluateJavascript("delete document[${JSONObject.quote(key)}]", null)
    }

    fun hit(view: WebView, url: String, x: Float, y: Float, mode: ElementMode, done: (List<ElementMatch>) -> Unit) {
        val picker = SceneAssets.read(view.context,"element-hit.js")
        view.evaluateJavascript("location.href === ${JSONObject.quote(url)} ? ($picker)($x,$y) : null") { raw ->
            val hit = runCatching {
                require(raw != null && raw.length<=8192)
                val data = JSONArray(raw)
                require(data.length() in 1..6)
                buildList {
                    for (i in 0 until data.length()) {
                        val row = data.getJSONArray(i)
                        val rule = runCatching { ElementRule(mode,row.getString(0)) }.getOrNull() ?: break
                        add(ElementMatch(rule,row.getInt(1).also { require(it > 0) }))
                    }
                }
            }.getOrNull()
            done(hit.orEmpty())
        }
    }
}
