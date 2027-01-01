package org.gribble.browser

import android.app.Application
import org.gribble.browser.downloads.DownloadDestination
import org.gribble.browser.downloads.DownloadQueue
import org.gribble.browser.downloads.downloadRestriction
import org.gribble.browser.downloads.DownloadRow
import org.gribble.browser.downloads.DownloadSettings
import org.gribble.browser.downloads.Transfer
import java.util.UUID

// Isolated no-history queue. No connection to a peer or server is required.
internal fun downloadQueueChecks(app: Application, ui: (() -> Unit) -> Unit) {
    // Simulate a handoff without modifying the phone's network settings.
    val policy = DownloadSettings.read(app, true).put("allowMetered", false)
    fun reason(online: Boolean = true, wifi: Boolean = true, metered: Boolean = false,
               roaming: Boolean = false, charging: Boolean = true) =
        downloadRestriction(policy, online, wifi, metered, roaming, charging)
    check(reason() == null)
    check(reason(metered = true) == "Metered network")
    check(reason() == null)
    policy.put("allowMetered", true).put("wifiOnly", true).put("chargingOnly", true)
    check(reason(metered = true) == null)
    check(reason(wifi = false) == "Wi-Fi required")
    check(reason(online = false) == "Offline")
    check(reason(roaming = true) == "Roaming")
    check(reason(charging = false) == "Connect a charger")

    // A missing grant must fail before creating a file or falling back to Downloads.
    val stale = "content://com.android.externalstorage.documents/tree/primary%3Agribble-${UUID.randomUUID()}"
    for (privateSession in listOf(false, true)) {
        val destination = DownloadDestination(app, stale, privateSession)
        check(runCatching { destination.checkAccess() }.exceptionOrNull() is SecurityException)
    }
    val regular = DownloadSettings.read(app).toString()
    try {
        ui {
            val queue = DownloadQueue.get(app,true)
            DownloadSettings.set(app,true,"mask","*name*.*ext*")
            val source = "https://example.invalid/document.zip"
            queue.enqueueHttp(source,"../../document.zip","",true)
            queue.enqueueHttp(source,"second.zip","",true)
            val first = queue.rows.value.first()
            check(first.name == "document.zip" && first.state == "paused")
            check(first.actions.containsAll(setOf("resume","cancel","remove")))
            check(runCatching { queue.enqueueHttp("file:///data/a","a","",true) }.isFailure)
            queue.action(first.id,"cancel")
            check(queue.rows.value.first().state == "canceled")
            queue.action(first.id,"remove")
            check(queue.rows.value.single().name == "second.zip")
            val blob = queue.startBlob("report.bin",78,"") {}
            queue.blobProgress(blob,45)
            check(queue.rows.value.last().bytes == 45L)
            queue.blobDone(blob,null,true)
            check(queue.rows.value.last().state == "failed")
            DownloadQueue.endPrivateSession()
            check(DownloadQueue.get(app,true).rows.value.isEmpty())
        }
        val row = DownloadRow(UUID.randomUUID().toString(),"test.zip","running","http")
        val state = Transfer(row,"https://example.invalid/test.zip","",cookie = "sensitive").snapshot()
        check("sensitive" !in state.toString())
        check(Transfer.restore(state).row.state == "paused")
        val seed = row.copy(kind="torrent", state="seeding", uploadedSize=65536, seedSeconds=37)
        val restoredSeed = Transfer.restore(Transfer(seed,"magnet:?xt=private","").snapshot()).row
        check(restoredSeed.uploadedSize == 65536L && restoredSeed.seedSeconds == 37L)
        check(restoredSeed.state == "paused")
        val terminal = Transfer(row.copy(state="complete"),"magnet:?xt=private","").snapshot()
        check(!terminal.has("source"))
        check(Transfer.restore(terminal).row.state == "complete")
        check(DownloadSettings.read(app).toString() == regular)
    } finally {
        ui { DownloadQueue.endPrivateSession() }
    }
}
