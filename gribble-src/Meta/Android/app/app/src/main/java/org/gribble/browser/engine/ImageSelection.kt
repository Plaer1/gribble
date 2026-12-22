package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.util.Base64
import android.webkit.WebView
import org.json.JSONObject

internal data class PageImage(val address: String, val png: ByteArray?)

internal fun imageAt(view: WebView, url: String, x: Float, y: Float, pixels: Boolean, done: (Result<PageImage>) -> Unit) {
    val script = """(() => {
        if (location.href !== ${JSONObject.quote(url)}) return null;
        const v = visualViewport;
        const img = document.elementFromPoint(v.offsetLeft + $x*v.width, v.offsetTop + $y*v.height);
        if (!(img instanceof HTMLImageElement)) return null;
        const address = img.currentSrc || img.src;
        if (address.length > 4096 || !address.startsWith('https://')) return {error:'address'};
        if (!$pixels) return {address};
        if (!img.naturalWidth || img.naturalWidth * img.naturalHeight > 4194304) return {error:'size'};
        try {
            const canvas = document.createElement('canvas');
            canvas.width = img.naturalWidth;
            canvas.height = img.naturalHeight;
            canvas.getContext('2d').drawImage(img,0,0);
            const data = canvas.toDataURL('image/png');
            if (!data.startsWith('data:image/png;base64,') || data.length > 2796226) return {error:'size'};
            return {address, png:data.slice(22)};
        } catch { return {error:'blocked'}; }
    })()"""
    view.evaluateJavascript(script) { raw ->
        done(runCatching {
            require(raw!=null && raw!="null") { uiText("Tap a page image.") }
            val selected = JSONObject(raw)
            when (selected.optString("error")) {
                "blocked" -> error(uiText("The page prevents reading this image. Try an address-only engine."))
                "size" -> error(uiText("Choose a loaded image under 4 megapixels and 2 MiB as PNG."))
                "address" -> error(uiText("Choose an image with an HTTPS address up to 4096 bytes."))
            }
            val address = selected.getString("address")
            require(address.toByteArray().size <= 4096 && httpsOrigin(address)!=null) { uiText("Choose an HTTPS image without credentials.") }
            val png = if (pixels) Base64.decode(selected.getString("png"),Base64.DEFAULT) else null
            require(png==null || png.size in 1..2097152) { uiText("The image exceeds 2 MiB.") }
            PageImage(address,png)
        })
    }
}

internal fun imageThumbnail(bytes: ByteArray): android.graphics.Bitmap {
    val options = android.graphics.BitmapFactory.Options().apply { inJustDecodeBounds = true }
    android.graphics.BitmapFactory.decodeByteArray(bytes,0,bytes.size,options)
    require(options.outMimeType=="image/png" && options.outWidth>0 && options.outHeight>0 &&
        options.outWidth.toLong()*options.outHeight <= 4194304) { uiText("Invalid PNG dimensions.") }
    options.inJustDecodeBounds=false
    while (maxOf(options.outWidth,options.outHeight)/options.inSampleSize.coerceAtLeast(1)>512) {
        options.inSampleSize=options.inSampleSize.coerceAtLeast(1)*2
    }
    return requireNotNull(android.graphics.BitmapFactory.decodeByteArray(bytes,0,bytes.size,options)) {
        uiText("Could not preview this image.")
    }
}
