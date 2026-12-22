package org.gribble.browser.pairing.alarms

import org.gribble.browser.uiText
import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import kotlin.concurrent.thread

class AlarmReceiver : BroadcastReceiver() {
    internal companion object {
        const val FIRE = "org.gribble.browser.alarm.FIRE"
        private const val STOP = "org.gribble.browser.alarm.STOP"
    }

    override fun onReceive(context: Context, intent: Intent) {
        val app = context.applicationContext
        val pending = goAsync()
        thread(name = "Gribble alarms") {
            try {
                val manager = checkNotNull(app.getSystemService(NotificationManager::class.java))
                when (intent.action) {
                    Intent.ACTION_BOOT_COMPLETED, Intent.ACTION_TIME_CHANGED,
                    Intent.ACTION_TIMEZONE_CHANGED, Intent.ACTION_MY_PACKAGE_REPLACED,
                    AlarmManager.ACTION_SCHEDULE_EXACT_ALARM_PERMISSION_STATE_CHANGED ->
                        PairingAlarms(app).reconcile(force = true)
                    STOP -> intent.data?.pathSegments?.firstOrNull()?.let { manager.cancel(it, 1) }
                    FIRE -> {
                        val parts = intent.data?.pathSegments ?: return@thread
                        if (parts.size != 3) return@thread
                        val revision = parts[1].toLongOrNull() ?: return@thread
                        val trigger = parts[2].toLongOrNull() ?: return@thread
                        PairingAlarms(app).fire(parts[0], revision, trigger) { alarm ->
                            val stop = PendingIntent.getBroadcast(app, 0,
                                Intent(app, AlarmReceiver::class.java).setAction(STOP).setData(intent.data),
                                PendingIntent.FLAG_IMMUTABLE)
                            val notice = Notification.Builder(app, PairingAlarms.CHANNEL)
                                .setSmallIcon(android.R.drawable.ic_lock_idle_alarm)
                                .setCategory(Notification.CATEGORY_ALARM)
                                .setVisibility(Notification.VISIBILITY_PRIVATE)
                                .setContentTitle(uiText("Gribble alarm"))
                                .setContentText(alarm.schedule.label.ifBlank { alarm.schedule.time })
                                .setContentIntent(stop).setAutoCancel(true).setTimeoutAfter(60_000L)
                                .addAction(Notification.Action.Builder(null, uiText("Stop"), stop).build())
                                .build()
                            notice.flags = notice.flags or Notification.FLAG_INSISTENT
                            manager.notify(alarm.id, 1, notice)
                        }
                    }
                }
            } catch (_: Exception) {
                android.util.Log.w("GribbleAlarms", "Alarm delivery or reconciliation failed")
            } finally {
                pending.finish()
            }
        }
    }
}
