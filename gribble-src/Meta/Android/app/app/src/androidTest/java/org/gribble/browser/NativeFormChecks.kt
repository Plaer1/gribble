package org.gribble.browser

import org.gribble.browser.data.ImageSearch
import org.gribble.browser.data.Provider
import org.gribble.browser.data.SearchRequest
import org.gribble.renderercheck.LiveSurface
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit.SECONDS

internal class ReceivedForm(val request: String, val type: String, val fields: String)

internal fun nativeFormChecks(view: LiveSurface, origin: String, forms: LinkedBlockingQueue<ReceivedForm>,
                              titles: LinkedBlockingQueue<String>, ui: (() -> Unit) -> Unit) {
    fun submit(path: String, search: SearchRequest.Remote, expected: String) {
        check(search.address == origin+path && search.form == expected)
        ui { view.navigate(search.address,search.form) }
        val received = forms.poll(12,SECONDS) ?: error("No native POST for $path")
        check(received.request.startsWith("POST $path HTTP/"))
        check(received.type.substringBefore(';') == "application/x-www-form-urlencoded")
        check(received.fields == expected)
        var title: String
        do {
            title = titles.poll(10,SECONDS) ?: error("Missing search response for $path")
        } while (title != path)
    }

    val engine = Provider("fixture","Loopback","loop","$origin/search-text","q={{searchTerms}}\nkey=a+b\nkey=&")
    submit("/search-text",engine.request("café +五%"),"q=caf%C3%A9+%2B%E4%BA%94%25&key=a%2Bb&key=%26")
    val image = ImageSearch("$origin/search-image","url={{imageUrl}}\ndata={{imageDataBase64}}")
    // Cross multiple pipe writes. This opaque test payload is never decoded as an image.
    val bytes = ByteArray(3*32768) { 0xff.toByte() }
    submit("/search-image",image.request("https://example.org/a?x=y",bytes),
        "url=https%3A%2F%2Fexample.org%2Fa%3Fx%3Dy&data="+"%2F".repeat(4*32768))
    check(forms.isEmpty())
}
