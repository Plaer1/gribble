package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import org.gribble.browser.model.DarkDrafts
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.text.font.FontFamily
import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONObject

internal data class FixCategory(val label: String, val example: String)

internal val fixCategories = linkedMapOf(
    "darkSites" to FixCategory(uiText("Dark sites"),"example.org\n*.example.net"),
    "detector" to FixCategory(uiText("Theme detection"),"example.org\n\nTARGET\nhtml\n\nMATCH\n[data-theme=dark]"),
    "dynamic" to FixCategory(uiText("Dynamic theme"),"example.org\n\nIGNORE IMAGE ANALYSIS\nimg.logo"),
    "inversion" to FixCategory(uiText("Inversion"),"example.org\n\nNO INVERT\nvideo"),
    "static" to FixCategory(uiText("Static theme"),"example.org\n\nNEUTRAL BG\nheader")
)

internal fun applyLocalFix(options: JSONObject, key: String, text: String): JSONObject {
    require(key in fixCategories)
    val copy = JSONObject(options.toString())
    copy.getJSONObject("localFixes").put(key,text)
    return AppearancePolicy.request("normalize",JSONObject().put("options",copy)).getJSONObject("options")
}

@Composable
internal fun LocalFixEditor(options: JSONObject, drafts: DarkDrafts, save: (JSONObject) -> Unit) {
    val saved = options.getJSONObject("localFixes")
    var key by drafts::fixKey
    var example by remember { mutableStateOf(false) }
    val category = fixCategories.getValue(key)
    val original = saved.getString(key)
    Choice(uiText("Local fixes"),key,fixCategories.mapValues { (name,item) ->
        item.label + if (drafts[name] != null) " •" else ""
    }) { key = it }
    DarkTextField(drafts,key,category.label,original) { save(applyLocalFix(options,key,it)) }
    TextButton(onClick={ example = !example }) { Text(if (example) uiText("Hide example") else uiText("Show example")) }
    if (fixCategories.keys.any { drafts[it]!=null }) Note(uiText("• marks unsaved rules. Apply each category separately."))
    if (example) {
        Note(if (key == "darkSites") uiText("Enter one site pattern per line.") else
            uiText("Start with the site, then the command and its selectors. Separate site groups with a line of equals signs."))
        Text(category.example,fontFamily=FontFamily.Monospace)
    }
}
