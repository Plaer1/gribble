package org.gribble.browser.data

import org.gribble.browser.uiText
import android.net.Uri
import android.util.Base64
import org.gribble.browser.engine.httpsOrigin
import org.json.JSONObject
import java.net.URLEncoder

private const val ADDRESS = "{{imageUrl}}"
private const val PIXELS = "{{imageDataBase64}}"
private const val MAX_PNG = 2 * 1024 * 1024
private const val MAX_FORM = 4 * 1024 * 1024

data class ImageSearch(val url: String, val form: String = "") {
    private val template get() = form.ifBlank { url }
    val needsPixels get() = PIXELS in template
    val needsAddress get() = ADDRESS in template
    val origin get() = httpsOrigin(url.replace(ADDRESS,"example").replace(PIXELS,"YWJj"))
    fun json() = JSONObject().put("url",url).put("form",form)

    fun validate() {
        require(url.length <= 8192 && form.length <= 65536 && url.startsWith("https://") &&
            origin != null && '%' !in Uri.parse(url).encodedAuthority.orEmpty() &&
            '{' !in Uri.parse(url).encodedAuthority.orEmpty() && '#' !in url) {
            uiText("Use a fixed HTTPS host for image search, without credentials or fragments.")
        }
        require(needsAddress || needsPixels) { uiText("Include %1 or %2 in the image request.", ADDRESS, PIXELS) }
        if (form.isNotBlank()) {
            require(ADDRESS !in url && PIXELS !in url && form.lines().filter(String::isNotBlank).all {
                val name = it.substringBefore('=')
                '=' in it && name.isNotBlank() && '{' !in name && '}' !in name
            }) { uiText("Use a fixed image URL and one name=value per line. Put placeholders in values.") }
        }
        val rest = template.replace(ADDRESS,"").replace(PIXELS,"")
        require('{' !in rest && '}' !in rest) { uiText("Unknown image placeholder.") }
    }

    fun request(source: String, png: ByteArray?): SearchRequest.Remote {
        validate()
        require(source.toByteArray().size <= 4096 && httpsOrigin(source)!=null) {
            uiText("Choose an HTTPS image address of up to 4096 bytes without credentials.")
        }
        val data = if (needsPixels) {
            require(png != null && png.size in 1..MAX_PNG) { uiText("This engine needs a PNG up to 2 MiB.") }
            Base64.encodeToString(png,Base64.NO_WRAP)
        } else ""
        val limit = if (form.isBlank()) 8192 else MAX_FORM
        fun count(token: String) = (template.length - template.replace(token,"").length) / token.length
        require(data.length.toLong()*count(PIXELS) + source.length.toLong()*count(ADDRESS) <= limit) { uiText("Image request too large. Use a smaller image or POST.") }
        fun encode(text: String) = URLEncoder.encode(text,"UTF-8")
        if (form.isBlank()) {
            val address = url.replace(ADDRESS,Uri.encode(source)).replace(PIXELS,Uri.encode(data))
            require(address.toByteArray().size <= limit && httpsOrigin(address)==origin) {
                uiText("Image URL too long or invalid. Use POST for larger images.")
            }
            return SearchRequest.Remote(address,null)
        }
        val body = buildString {
            for (row in form.lines().filter(String::isNotBlank)) {
                if (isNotEmpty()) append('&')
                append(encode(row.substringBefore('=').trim())).append('=')
                append(encode(row.substringAfter('=').replace(ADDRESS,source).replace(PIXELS,data)))
                require(length <= MAX_FORM) { uiText("Image form exceeds 4 MiB.") }
            }
        }
        return SearchRequest.Remote(url,body)
    }
}

internal fun UserSettings.imageProvider() = allProviders().find { it.key==imageEngine && it.image!=null }
