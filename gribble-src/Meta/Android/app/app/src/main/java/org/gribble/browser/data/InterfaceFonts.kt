package org.gribble.browser.data

import org.gribble.browser.uiText
import android.graphics.Typeface

// Keep the stored phone keys stable. LibWebView uses missing for theme and "" for system.
internal fun resolvedInterfaceFont(key: String, palette: String): String =
    if (key != "theme") key else if (palette == "open-clank") "comic" else "system"

internal fun installedInterfaceFont(name: String) =
    Typeface.create(name,Typeface.NORMAL) != Typeface.DEFAULT

internal val desktopFonts by lazy {
    val families = linkedMapOf("system" to "", "comic" to "Comic Clank", "serif" to "serif",
        "mono" to "monospace", "cursive" to "cursive")
    // Android silently substitutes the default typeface for unknown family names.
    for (name in listOf("sans-serif-condensed", "serif-monospace", "casual", "sans-serif-smallcaps",
        "source-sans-pro", "roboto-flex", "sans-serif-light", "sans-serif-medium", "sans-serif-black",
        "sans-serif-condensed-light", "sans-serif-condensed-medium")) {
        if (installedInterfaceFont(name)) families[name] = name
    }
    families.toMap()
}

internal fun fontChoices(palette: String): Map<String,String> {
    val theme = if (resolvedInterfaceFont("theme",palette) == "comic") "Comic Clank" else uiText("System")
    return mapOf("theme" to uiText("Theme default (%1)", theme)) + desktopFonts.mapValues { (key,name) ->
        when (key) {
            "system" -> uiText("System")
            "comic" -> name
            else -> name.split('-').joinToString(" ") { it.replaceFirstChar(Char::uppercase) }
        }
    }
}
