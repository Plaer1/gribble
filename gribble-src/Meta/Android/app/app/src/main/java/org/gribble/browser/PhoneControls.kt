package org.gribble.browser

import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.WidgetLayout
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

internal val translationTargets = linkedMapOf(
    "en" to "English", "es" to "Español", "fr" to "Français", "de" to "Deutsch",
    "ja" to "日本語", "zh-CN" to "中文", "ko" to "한국어", "pt" to "Português",
    "ru" to "Русский", "ar" to "العربية"
)

// The temporary Hub has no access to live WebViews. Exchange only these choices.
private val switches = mapOf(
    "gribbleByDefault" to UserSettings::gribbleByDefault,
    "restoreGribble" to UserSettings::restoreGribble,
    "restoreGribbleHistory" to UserSettings::restoreGribbleHistory,
    "dashboardFavorites" to UserSettings::showBookmarksOnNewTab,
    "historyOff" to UserSettings::privateSession,
    "cookies" to UserSettings::acceptCookies,
    "thirdParty" to UserSettings::acceptThirdPartyCookies,
    "javascript" to UserSettings::javaScriptEnabled,
    "storage" to UserSettings::domStorageEnabled,
    "images" to UserSettings::images,
    "desktop" to UserSettings::requestDesktopSite,
    "comic" to UserSettings::comicStyle,
    "github" to UserSettings::github,
    "youtube" to UserSettings::youtube,
    "webViewScrollbars" to UserSettings::scrollbars,
    "loadingWallpaper" to UserSettings::loadingWallpaper,
    "pause" to UserSettings::suspendHidden
)

internal class PhoneControls {
    private val edits = JSONObject()

    fun seed(prefs: UserSettings, isolated: Boolean): JSONObject {
        val initial = JSONObject()
        for ((name,property) in switches) initial.put(name,property.get(prefs))
        return initial.put("isolated",isolated)
            .put("languages",JSONObject(translationTargets))
            .put("translation",prefs.translateTarget.takeIf { it in translationTargets } ?: "en")
    }

    fun stage(message: String): Boolean {
        val parts = message.split('/',limit=3)
        if (parts.size != 3 || parts.first() != "phone-control") return false
        val (_,key,value) = parts
        when {
            key == "widgets" -> {
                if (runCatching { WidgetLayout.parse(value) }.isFailure) return false
                edits.put(key,value)
            }
            key == "translation" && value in translationTargets -> edits.put(key,value)
            key in switches -> edits.put(key,value.toBooleanStrictOrNull() ?: return false)
            else -> return false
        }
        return true
    }

    fun result(): String = edits.toString()

    companion object {
        fun prepare(raw: String): BrowserModel.() -> Unit {
            val changes = JSONObject(raw)
            val flags = mutableMapOf<String,Boolean>()
            var target: String? = null
            var widgets: WidgetLayout? = null
            for (key in changes.keys()) {
                val value = changes.get(key)
                if (key == "widgets") {
                    require(value is String)
                    widgets = WidgetLayout.parse(value)
                } else if (key == "translation") {
                    require(value is String && value in translationTargets)
                    target = value
                } else {
                    require(key in switches && value is Boolean)
                    flags[key] = value
                }
            }
            return {
                widgets?.applyTo(settings)
                target?.let(::updateTranslateLang)
                // Configure storage and scripts before any user-agent change can reload a site.
                for ((name,value) in flags) {
                    if (switches.getValue(name).get(settings) == value) continue
                    when (name) {
                        "restoreGribble" -> updateGribbleRestore(value)
                        "restoreGribbleHistory" -> updateGribbleHistory(value)
                        "historyOff" -> updatePrivateSession(value)
                        "cookies" -> updateAcceptCookies(value)
                        "thirdParty" -> updateAcceptThirdPartyCookies(value)
                        "javascript" -> updateJavaScript(value)
                        "comic" -> updateComicStyle(value)
                        "storage" -> updateDomStorage(value)
                        "desktop" -> Unit
                        else -> switches.getValue(name).set(settings,value)
                    }
                }
                engine.updateViews()
                flags["desktop"]?.takeIf { it != isDesktopMode }?.let(::updateDesktopMode)
            }
        }
    }
}
