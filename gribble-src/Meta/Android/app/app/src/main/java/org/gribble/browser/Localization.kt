package org.gribble.browser

import android.app.Application
import android.content.res.Configuration
import androidx.compose.runtime.Composable
import androidx.compose.ui.platform.LocalContext
import org.json.JSONObject

/** Only UI-owned labels go through this catalog. URLs, tab names and stored settings stay unchanged. */
class GribbleApplication : Application() {
    override fun onCreate() {
        super.onCreate()
        retireRemoteAccess()
        loadStrings(resources.configuration)
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        loadStrings(newConfig)
    }

    private var language: String? = null
    private fun loadStrings(config: Configuration) {
        val current = config.locales[0]?.language
        if (current == language) return
        val file = when (current) {
            "zh" -> "zh-CN"
            "hi" -> "hi"
            else -> null
        }
        messages = if (file == null) emptyMap() else runCatching {
            val json = JSONObject(assets.open("locales/$file.json").bufferedReader().use { it.readText() })
            buildMap {
                for (key in json.keys()) {
                    val value = json.optString(key)
                    if (value.isNotBlank()) put(key, value)
                }
            }
        }.getOrDefault(emptyMap())
        language = current
    }
}

@Volatile private var messages: Map<String, String> = emptyMap()
// Embedded first-party widgets use the same helper as the native about pages.
internal fun uiMessagesForWeb(): String = JSONObject(messages).toString().replace("<", "\\u003c")

private val slot = Regex("%([1-9][0-9]*)")

internal fun uiText(english: String): String = messages[english] ?: english

// Replace each slot once so an argument like "%2" stays literal.
internal fun uiText(english: String, vararg args: Any?): String =
    slot.replace(uiText(english)) { match ->
        val index = match.groupValues[1].toIntOrNull()
        if (index != null && index <= args.size) args[index - 1].toString() else match.value
    }

@Composable
internal fun englishStringResource(id: Int, vararg args: Any?): String {
    val resources = LocalContext.current.resources
    val key = resources.getString(id)
    if (args.isEmpty()) return uiText(key)
    if (id == R.string.tab_count) return resources.getString(id, *args)
    return uiText(key.replace("%1\$s", "%1"), *args)
}
