package org.gribble.browser.data

import org.gribble.browser.uiText
import org.json.JSONArray
import org.json.JSONObject
import java.net.URLDecoder

private const val TERMS = "{{searchTerms}}"

private fun requestRecord(url: String, form: String, image: Boolean = false): JSONObject {
    val record = JSONObject().put("url",url).put("method",if (form.isBlank()) "get" else "post-form")
    if (form.isBlank()) return record
    // Older Android profiles store a pre-encoded query body with a %s marker.
    val legacy = !image && TERMS !in form
    val lines = if (legacy) form.split('&') else form.lines().filter(String::isNotBlank)
    val params = JSONArray()
    for (line in lines) {
        fun decode(value: String) = if (legacy)
            URLDecoder.decode(value.replace("%s",TERMS),"UTF-8") else value
        val name = decode(line.substringBefore('=')).trim()
        val value = decode(line.substringAfter('='))
        require(name.toByteArray().size in 1..4096 && value.toByteArray().size <= 4096)
        params.put(JSONObject().put("name",name).put("value",value))
    }
    require(params.length() in 1..64)
    return record.put("parameters",params)
}

internal fun Provider.desktopRecord(id: String, order: Int): JSONObject {
    val row = requestRecord(url,form).put("id",id).put("order",order)
        .put("name",name).put("nickname",nickname).put("enabled",enabled)
    if (suggest.isNotBlank()) row.put("suggestionsUrl",suggest)
        .put("suggestionsFormat",if (format == "phrases") "duckduckgo" else "open-search")
    if (image != null) row.put("imageSearch",requestRecord(image.url,image.form,true))
    return row
}

private fun JSONObject.formFields(): String {
    if (getString("method") == "get") return ""
    require(getString("method") == "post-form")
    val params = getJSONArray("parameters")
    require(params.length() in 1..64)
    return (0 until params.length()).joinToString("\n") { index ->
        val item = params.getJSONObject(index)
        val name = item.getString("name")
        val value = item.getString("value")
        require(name.isNotBlank() && name == name.trim() && '=' !in name)
        require((name + value).none { it == '\n' || it == '\r' })
        require(name.toByteArray().size <= 4096 && value.toByteArray().size <= 4096)
        "$name=$value"
    }
}

internal fun JSONObject.androidProvider(key: String): Provider {
    val image = optJSONObject("imageSearch")?.let { ImageSearch(it.getString("url"), it.formFields()) }
    val format = when (optString("suggestionsFormat","open-search")) {
        "duckduckgo" -> "phrases"
        "open-search" -> "opensearch"
        else -> error(uiText("Unsupported suggestion format"))
    }
    return Provider(key,getString("name"),getString("nickname").lowercase(),getString("url"),
        formFields(),optString("suggestionsUrl"),format,getBoolean("enabled"),image).also { it.validate() }
}
