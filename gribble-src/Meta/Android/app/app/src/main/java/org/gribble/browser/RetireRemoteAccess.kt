package org.gribble.browser

import android.app.job.JobScheduler
import android.content.Context
import android.content.Intent
import android.net.Uri
import java.security.KeyStore
import kotlin.concurrent.thread

// Upgrade only. No contact with a relay or distributor. Leave browser and alarm data alone.
internal fun Context.retireRemoteAccess() {
    val done = noBackupFilesDir.resolve("remote-access-retired")
    if (done.exists()) return
    thread(name = "RetireRemoteAccess", isDaemon = true) {
        runCatching {
            getSystemService(JobScheduler::class.java)?.cancel(0x475241)
            val phone = getSharedPreferences("gribble.pairing.phone", Context.MODE_PRIVATE)
            phone.getString("tree", null)?.let { value ->
                val uri = Uri.parse(value)
                val grant = contentResolver.persistedUriPermissions.firstOrNull { it.uri == uri }
                var flags = 0
                if (grant?.isReadPermission == true) flags = Intent.FLAG_GRANT_READ_URI_PERMISSION
                if (grant?.isWritePermission == true && phone.getBoolean("create", false))
                    flags = flags or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                if (flags != 0) contentResolver.releasePersistableUriPermission(uri, flags)
            }
            val prefix = "org.gribble.browser.pairing.v1"
            val keys = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
            keys.aliases().toList().filter { it == prefix || it.startsWith("$prefix.") }
                .forEach { keys.deleteEntry(it) }
            for (name in listOf("gribble.pairing.phone", "gribble.pairing.v1", "gribble.alarm-wake"))
                check(deleteSharedPreferences(name))
            val journal = noBackupFilesDir.resolve("pairing-v1.sqlite3")
            if (journal.exists()) check(android.database.sqlite.SQLiteDatabase.deleteDatabase(journal))
            done.createNewFile()
        }.onFailure {
            android.util.Log.w("Gribble", "Will retry retiring legacy device grants on next launch")
        }
    }
}
