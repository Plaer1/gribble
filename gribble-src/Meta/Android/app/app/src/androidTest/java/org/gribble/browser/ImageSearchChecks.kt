package org.gribble.browser

import android.app.Application
import android.webkit.WebView
import org.gribble.browser.data.*
import org.gribble.browser.engine.PageImage
import org.gribble.browser.engine.imageAt
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun imageSearchChecks(app: Application) {
    val prefs = UserSettings(app)
    val old = prefs.catalogProviders()
    val source = "https://photo.invalid/sun+a.png?c=x%20y&size=3"
    val get = ImageSearch("https://engine.invalid/find?img={{imageUrl}}")
    val image = Provider("custom:photo","Photo fixture","testphoto","https://engine.invalid/?q=%s",image=get)
    image.validate()
    val encoded = "https%3A%2F%2Fphoto.invalid%2Fsun%2Ba.png%3Fc%3Dx%2520y%26size%3D3"
    check(get.request(source,null)==SearchRequest.Remote("https://engine.invalid/find?img=$encoded",null))
    val upload = ImageSearch("https://engine.invalid/find","url={{imageUrl}}\nimage={{imageDataBase64}}\nlang=en us")
    val bytes = byteArrayOf(-5,-1)
    check(upload.request(source,bytes).form=="url=$encoded&image=%2B%2F8%3D&lang=en+us")
    check(ImageSearch("https://engine.invalid/find?b={{imageDataBase64}}").request(source,bytes).address.endsWith("b=%2B%2F8%3D"))
    for (bad in listOf("https://{{imageUrl}}/","https://bad:pass@engine.invalid/?q={{imageUrl}}",
        "https://engine.invalid:99999/?q={{imageUrl}}","https://engine.invalid/no-placeholder","http://engine.invalid/{{imageUrl}}")) {
        check(runCatching { ImageSearch(bad).validate() }.isFailure) { bad }
    }
    check(runCatching { image.copy(url="https://bad:99999/?q=%s").validate() }.isFailure)
    check(runCatching { upload.copy(form="bad\nq={{imageUrl}}").validate() }.isFailure)
    check(runCatching { get.request("https://name@photo.invalid/",null) }.isFailure)
    check(runCatching { get.request(source+"x".repeat(4096),null) }.isFailure)
    check(runCatching { upload.request(source,null) }.isFailure)
    check(runCatching { upload.request(source,ByteArray(2097153)) }.isFailure)
    check(runCatching { upload.copy(form="a={{imageDataBase64}}\nb={{imageDataBase64}}").request(source,ByteArray(2097152)) }.isFailure)
    prefs.saveCatalog(old+image)
    prefs.imageEngine=image.key
    check(UserSettings(app).imageProvider()==image)
    prefs.saveCatalog(old+image.copy(image=upload))
    check(UserSettings(app).imageProvider()?.image==upload)
    prefs.saveCatalog(old+image.copy(enabled=false))
    check(prefs.imageEngine.isEmpty() && prefs.imageProvider()==null)
    prefs.saveCatalog(old)
}

internal fun imageSelectionChecks(view: WebView, url: String, ui: (() -> Unit) -> Unit) {
    fun select(expected: String, pixels: Boolean): Result<PageImage> {
        val done = CountDownLatch(1)
        var result: Result<PageImage>? = null
        ui { imageAt(view,expected,.5f,.5f,pixels) { result=it; done.countDown() } }
        check(done.await(15,TimeUnit.SECONDS))
        return requireNotNull(result)
    }
    val address = select(url,false).getOrThrow()
    check(address.address=="https://route.invalid/slow.png" && address.png==null)
    val png = requireNotNull(select(url,true).getOrThrow().png)
    check(org.gribble.browser.engine.imageThumbnail(png).width==2)
    check(png.take(4)==listOf<Byte>(-119,80,78,71))
    check(select("$url/old",true).isFailure)
}
