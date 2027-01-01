package org.gribble.browser.downloads

import android.app.*
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder
import kotlinx.coroutines.*
import org.gribble.browser.MainActivity
import org.gribble.browser.uiText

/** Only user-started jobs keep a foreground service. Android 15 limits the
 * dataSync budget; pause and checkpoint rather than trying to restart it. */
class DownloadService : Service() {
    private val scope = CoroutineScope(Dispatchers.Main.immediate + SupervisorJob())
    private var ticker: Job? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == PAUSE) {
            DownloadQueue.pauseTransfers("Paused")
            stopSelf()
            return START_NOT_STICKY
        }
        val manager = checkNotNull(getSystemService(NotificationManager::class.java))
        manager.createNotificationChannel(NotificationChannel(ACTIVE,uiText("Active downloads"),NotificationManager.IMPORTANCE_LOW))
        val pause = PendingIntent.getService(this,0,Intent(this,DownloadService::class.java).setAction(PAUSE),
            PendingIntent.FLAG_IMMUTABLE)
        fun notification(count: Int) = Notification.Builder(this,ACTIVE)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(uiText("Downloads"))
            .setContentText(uiText("Active") + " · " + count)
            .setOngoing(true).setOnlyAlertOnce(true).setContentIntent(open(this))
            .addAction(Notification.Action.Builder(null,uiText("Pause"),pause).build()).build()
        try {
            startForeground(ID,notification(DownloadQueue.liveCount()),ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } catch (_: RuntimeException) {
            DownloadQueue.pauseTransfers("Open Gribble to resume downloads")
            stopSelf()
            return START_NOT_STICKY
        }
        if (ticker?.isActive != true) ticker = scope.launch {
            var previous = DownloadQueue.liveCount()
            while (true) {
                delay(1000)
                val count = DownloadQueue.liveCount()
                if (count == 0) break
                if (count != previous) manager.notify(ID,notification(count))
                previous = count
            }
            stopSelf()
        }
        return START_NOT_STICKY
    }

    override fun onTimeout(startId: Int, fgsType: Int) {
        DownloadQueue.pauseTransfers("Android background time limit")
        stopSelf()
    }

    override fun onDestroy() {
        scope.cancel()
        super.onDestroy()
    }

    companion object {
        private const val ACTIVE = "download_work"
        private const val ID = 10019
        private const val PAUSE = "org.gribble.browser.PAUSE_DOWNLOADS"
        private fun open(context: Context) = PendingIntent.getActivity(context,0,
            Intent(context,MainActivity::class.java).setAction("org.gribble.browser.DOWNLOADS"),PendingIntent.FLAG_IMMUTABLE)

        internal fun begin(context: Context) {
            try { context.startForegroundService(Intent(context,DownloadService::class.java)) }
            catch (_: RuntimeException) { DownloadQueue.pauseTransfers("Open Gribble to resume downloads") }
        }

        internal fun finished(context: Context, row: DownloadRow, sound: Boolean) {
            runCatching {
                val manager = checkNotNull(context.getSystemService(NotificationManager::class.java))
                if (!manager.areNotificationsEnabled()) return
                val channel = if (sound) "download_finished" else "download_finished_silent"
                manager.createNotificationChannel(NotificationChannel(channel,uiText("Completed downloads"),
                    if (sound) NotificationManager.IMPORTANCE_DEFAULT else NotificationManager.IMPORTANCE_LOW))
                manager.notify(row.id, ID, Notification.Builder(context,channel)
                    .setSmallIcon(android.R.drawable.stat_sys_download_done)
                    .setContentTitle(uiText("Download complete")).setContentText(row.name)
                    .setContentIntent(open(context)).setAutoCancel(true).build())
            }
        }
    }
}
