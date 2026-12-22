package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.net.Uri
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import java.io.ByteArrayOutputStream
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicInteger
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.exemptSites
import org.gribble.browser.data.blockingHost

internal object GribbleFilter {
    init { System.loadLibrary("gribble-filter") }
    private external fun matches(url: ByteArray, source: ByteArray, type: ByteArray, method: ByteArray): Boolean
    private external fun replaceRules(rules: ByteArray, starter: Boolean, tags: Int): Boolean
    private external fun cosmeticCss(url: ByteArray, classes: ByteArray, ids: ByteArray, ignore: Boolean): ByteArray?

    private val compiler = Executors.newSingleThreadExecutor()
    @Volatile private var pending: CountDownLatch? = null
    private data class Rules(val starter: Boolean,val text: String,val subscriptions: String,val dynamic: String, val tags: Int)
    @Volatile private var dynamic: DynamicRules? = null
    private var requested: Rules? = null
    private val busy = MutableStateFlow(false)
    private val errorMessage = MutableStateFlow("")
    val compiling = busy.asStateFlow()
    val failure = errorMessage.asStateFlow()
    @Volatile private var exceptions = emptySet<String>()
    val count = AtomicInteger()
    data class Entry(val site: String,val destination: String,val kind: String,val decision: String, val timeMs: Long = System.currentTimeMillis())
    private val log = ArrayDeque<Entry>()
    @Volatile private var logging = false
    @Synchronized fun snapshot() = log.toList()
    @Synchronized fun clear(since: Long = Long.MIN_VALUE) { log.removeAll { it.timeMs >= since } }
    @Synchronized private fun record(entry: Entry) {
        if (!logging) return
        if (log.size >= 200) log.removeLast()
        log.addFirst(entry)
    }

    fun exempt(host: String) = exceptions.isNotEmpty() && blockingHost(host) in exceptions

    external fun starterRules(): String

    fun widgetRules(prefs: UserSettings) = buildString {
        if (prefs.blockFacebook) append("||connect.facebook.net^\n")
        if (prefs.blockTwitter) append("||platform.twitter.com^\n")
        if (prefs.blockLinkedIn) append("||platform.linkedin.com^\n")
    }

    fun configure(prefs: UserSettings) {
        logging = prefs.filterLog
        if (!logging) clear()
        exceptions = prefs.exemptSites()
        val extra = buildString {
            append(widgetRules(prefs))
            if (prefs.blockFonts) append("*\$font\n")
            if (prefs.blockScripts) append("*\$script\n")
            if (prefs.useMyFilters) append(prefs.filterRules)
        }
        val next = Rules(prefs.starterFilters,extra,prefs.subscriptions,prefs.dynamicRules,prefs.embedMask)
        if (requested == next && errorMessage.value.isEmpty()) return
        requested = next
        val gate = CountDownLatch(1)
        pending = gate
        busy.value = true
        val directory = prefs.filterDirectory
        compiler.execute {
            try {
                if (pending !== gate) return@execute
                val parsed = if (next.dynamic.isBlank()) null else DynamicRules(next.dynamic) { prefs.publicSuffixes }
                val data = ByteArrayOutputStream()
                data.write(next.text.toByteArray())
                for (entry in FilterLists.saved(next.subscriptions)) if (entry.enabled) {
                    data.write(10)
                    entry.file(directory).openRead().use { it.copyTo(data) }
                }
                check(replaceRules(data.toByteArray(),next.starter,next.tags)) { uiText("Gribble could not load the filter rules.") }
                dynamic = parsed
                errorMessage.value = ""
            } catch (error: Exception) {
                errorMessage.value = error.message ?: uiText("Filter list could not be read.")
                // Install local rules on a cold start even if a cached file disappeared.
                if (!initialized) replaceRules(next.text.toByteArray(),next.starter,next.tags)
            } finally {
                if (pending === gate) {
                    initialized = true
                    busy.value = false
                }
                gate.countDown()
            }
        }
    }
    private var initialized = false

    // Both call sites run away from the main thread. Wait for the most recent rule set.
    fun ready() {
        while (true) {
            val gate = pending ?: return
            gate.await()
            if (gate === pending) return
        }
    }

    fun css(url: String, classes: String, ids: String, ignore: Boolean): String {
        ready()
        return cosmeticCss(url.toByteArray(),classes.toByteArray(),ids.toByteArray(),ignore)?.decodeToString().orEmpty()
    }

    fun blocked(url: Uri, source: String, type: String, method: String, privateTab: Boolean): Boolean {
        ready()
        val host = Uri.parse(source).host?.lowercase().orEmpty()
        val bypass = exempt(host)
        val decision = if (bypass) null else dynamic?.decide(host,url.host.orEmpty(),type)
        val blocked = when {
            bypass || decision=="allow" -> false
            decision=="block" -> true
            else -> matches(url.toString().toByteArray(),source.toByteArray(),type.toByteArray(),method.toByteArray())
        }
        if (logging && !privateTab) record(Entry(host,url.host.orEmpty(),type,when {
            bypass -> uiText("Exempt")
            decision=="allow" -> uiText("Allowed by rule")
            decision=="block" -> uiText("Blocked by rule")
            blocked -> uiText("Blocked")
            else -> uiText("Allowed")
        }))
        return blocked
    }

    fun intercept(request: WebResourceRequest, source: String, privateTab: Boolean): WebResourceResponse? {
        if (request.isForMainFrame || request.url.scheme !in listOf("https", "http")) return null
        val dest = request.requestHeaders.entries.firstOrNull { it.key.equals("Sec-Fetch-Dest",true) }?.value
        val type = when (dest) {
            "iframe","frame" -> "subdocument"
            "style" -> "stylesheet"
            "video","audio" -> "media"
            "empty" -> "xmlhttprequest"
            null,"" -> when (request.url.path?.substringAfterLast('.')?.lowercase()) {
                "woff","woff2","ttf","otf" -> "font"
                "js","mjs" -> "script"
                "css" -> "stylesheet"
                "jpg","jpeg","gif","png","webp","svg","avif" -> "image"
                else -> "other"
            }
            else -> dest
        }
        if (!blocked(request.url,source,type,request.method,privateTab)) return null
        if (!privateTab) count.incrementAndGet()
        return WebResourceResponse("text/plain","UTF-8",403,"Blocked",emptyMap(),byteArrayOf().inputStream())
    }
}
