package org.gribble.browser

import org.gribble.browser.engine.CAN_UNLOAD
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

internal fun discardChecks(browser: org.gribble.browser.model.BrowserModel, id: Int, ui: (() -> Unit) -> Unit) {
    fun evaluate(script: String): String? {
        val done = CountDownLatch(1)
        var result: String? = null
        ui {
            requireNotNull(browser.engine.webViewForTab(id)).evaluateJavascript(script) {
                result = it
                done.countDown()
            }
        }
        check(done.await(10, TimeUnit.SECONDS))
        return result
    }
    check(evaluate(CAN_UNLOAD) == "true")
    evaluate("document.body.innerHTML = '<textarea>saved</textarea>';document.querySelector('textarea').value='unsaved'")
    check(evaluate(CAN_UNLOAD) == "false")
    ui { browser.engine.checkBeforeDiscard(id) { true } }
    check(evaluate(CAN_UNLOAD) == "false")
    evaluate("document.body.innerHTML = '<div contenteditable=true>draft</div>'")
    check(evaluate(CAN_UNLOAD) == "false")
    evaluate("document.body.innerHTML = '<video></video>';Object.defineProperty(document.querySelector('video'),'paused',{value:false})")
    check(evaluate(CAN_UNLOAD) == "false")
    evaluate("document.body.innerHTML = '<p>awake</p>'")
    check(evaluate(CAN_UNLOAD) == "true")
    val callback = CountDownLatch(1)
    ui { browser.engine.checkBeforeDiscard(id) { callback.countDown(); false } }
    check(callback.await(10,TimeUnit.SECONDS))
    check(evaluate(CAN_UNLOAD) == "true")
}
