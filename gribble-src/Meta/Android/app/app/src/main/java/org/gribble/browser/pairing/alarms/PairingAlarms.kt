package org.gribble.browser.pairing.alarms

import org.gribble.browser.uiText
import android.app.AlarmManager
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.media.AudioAttributes
import android.media.RingtoneManager
import android.net.Uri
import java.time.Instant
import java.time.ZoneId
import java.util.UUID
import kotlinx.coroutines.flow.MutableStateFlow
import org.gribble.browser.pairing.client.PairingFailure
import org.json.JSONArray
import org.json.JSONObject

private fun JSONObject.schedule(): AlarmSchedule {
    val days = getJSONArray("days")
    require(days.length() <= 7)
    return AlarmSchedule(get("label") as String, get("time") as String, List(days.length()) {
        val day = days.get(it)
        require(day is Int || day is Long)
        require((day as Number).toLong() in 1L..7L)
        day.toInt()
    })
}

internal data class OwnedAlarm(
    val id: String,
    val owner: String?,
    val schedule: AlarmSchedule,
    val enabled: Boolean = true,
    val revision: Long = 1,
    val trigger: Long = 0
) {
    fun json(scheduled: Boolean) = JSONObject()
        .put("alarm", id).put("revision", revision).put("enabled", enabled).put("scheduled", scheduled)
        .put("label", schedule.label).put("time", schedule.time).put("days", JSONArray(schedule.days))
}

class PairingAlarms(context: Context) {
    private val app = context.applicationContext
    private val store = app.getSharedPreferences("gribble.alarms.v1", Context.MODE_PRIVATE)
    private val manager = checkNotNull(app.getSystemService(AlarmManager::class.java))
    private val notices = checkNotNull(app.getSystemService(NotificationManager::class.java))
    val capabilities = setOf("alarms.list", "alarms.get", "alarms.create", "alarms.update",
        "alarms.enable", "alarms.disable", "alarms.delete")

    internal companion object {
        const val CHANNEL = "gribble.alarms"
        private val lock = Any()
        val changes = MutableStateFlow(0L)
    }

    internal fun exactAllowed() = manager.canScheduleExactAlarms()
    internal fun notificationsAllowed() = notices.areNotificationsEnabled() &&
        notices.getNotificationChannel(CHANNEL)?.importance != NotificationManager.IMPORTANCE_NONE

    private fun read(id: String): OwnedAlarm? {
        val data = store.getString(id, null)?.let(::JSONObject) ?: return null
        return OwnedAlarm(id, if (data.has("owner")) data.getString("owner") else null,
            data.schedule(), data.getBoolean("enabled"), data.getLong("revision"), data.getLong("trigger"))
    }

    private fun token(id: String, revision: Long, trigger: Long, create: Boolean): PendingIntent? {
        val intent = Intent(app, AlarmReceiver::class.java).setAction(AlarmReceiver.FIRE)
            .setData(Uri.parse("gribble-alarm://fire/$id/$revision/$trigger"))
        return PendingIntent.getBroadcast(app, 0, intent, PendingIntent.FLAG_IMMUTABLE or
            if (create) PendingIntent.FLAG_UPDATE_CURRENT else PendingIntent.FLAG_NO_CREATE)
    }

    private fun cancel(old: OwnedAlarm) {
        if (old.trigger == 0L) return
        token(old.id, old.revision, old.trigger, false)?.let {
            manager.cancel(it)
            it.cancel()
        }
    }

    private fun persist(alarm: OwnedAlarm) {
        val data = alarm.json(false).put("owner", alarm.owner).put("trigger", alarm.trigger)
        if (!store.edit().putString(alarm.id, data.toString()).commit()) throw PairingFailure("unknown_outcome")
    }

    // A persisted intent to enable an alarm is separate from an accepted OS schedule.
    private fun replace(old: OwnedAlarm?, next: OwnedAlarm): OwnedAlarm {
        val pending = next.copy(trigger = 0)
        persist(pending)
        old?.let(::cancel)
        changes.value++
        if (!pending.enabled || !exactAllowed() || !notificationsAllowed()) return pending
        val trigger = pending.schedule.next(Instant.now(), ZoneId.systemDefault()).toEpochMilli()
        val operation = checkNotNull(token(pending.id, pending.revision, trigger, true))
        try {
            manager.setExactAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, trigger, operation)
        } catch (_: SecurityException) {
            operation.cancel()
            return pending
        } catch (_: IllegalStateException) {
            operation.cancel()
            return pending
        }
        return pending.copy(trigger = trigger).also(::persist)
    }

    internal fun scheduled(alarm: OwnedAlarm) = alarm.enabled && alarm.trigger > System.currentTimeMillis() &&
        exactAllowed() && notificationsAllowed() && token(alarm.id, alarm.revision, alarm.trigger, false) != null

    internal fun records(): List<OwnedAlarm> = synchronized(lock) {
        store.all.keys.mapNotNull(::read).sortedBy { it.schedule.time }
    }

    fun reconcile(force: Boolean = false): Unit = synchronized(lock) {
        if (notices.getNotificationChannel(CHANNEL) == null) {
            val channel = NotificationChannel(CHANNEL, uiText("Gribble alarms"), NotificationManager.IMPORTANCE_HIGH)
            channel.setSound(RingtoneManager.getDefaultUri(RingtoneManager.TYPE_ALARM),
                AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ALARM).build())
            notices.createNotificationChannel(channel)
        }
        for (record in records()) {
            if (!record.enabled) continue
            val now = System.currentTimeMillis()
            // Let the receiver consume a recently due occurrence instead of postponing it on resume.
            if (!force && record.trigger in (now - 60_000)..now) continue
            if (force || (!scheduled(record) && (record.trigger != 0L || (exactAllowed() && notificationsAllowed()))))
                replace(record, record)
        }
        changes.value++
    }

    internal fun fire(id: String, revision: Long, trigger: Long, notify: (OwnedAlarm) -> Unit) = synchronized(lock) {
        val alarm = read(id) ?: return@synchronized
        if (!alarm.enabled || alarm.revision != revision || alarm.trigger != trigger || trigger == 0L) return@synchronized
        val repeat = alarm.schedule.days.isNotEmpty()
        replace(alarm, alarm.copy(revision = alarm.revision + 1, enabled = repeat))
        if (notificationsAllowed()) notify(alarm)
    }

    internal fun execute(owner: String?, method: String, params: JSONObject, permitted: () -> Boolean = { true }): JSONObject =
        synchronized(lock) {
            if (!permitted()) throw PairingFailure("denied")
            if (method !in capabilities) throw PairingFailure("unsupported")
            if (method == "alarms.list") {
                val rows = records().filter { it.owner == owner }.map { it.json(scheduled(it)) }
                return@synchronized JSONObject().put("alarms", JSONArray(rows))
            }
            val old = if (method == "alarms.create") null else
                read(params.getString("alarm"))?.takeIf { owner == null || it.owner == owner }
                    ?: throw PairingFailure("stale_target")
            if (old != null) {
                if (method == "alarms.get") return@synchronized old.json(scheduled(old))
                if (params.getLong("revision") != old.revision) throw PairingFailure("stale_target")
            }
            val next = when (method) {
                "alarms.create" -> {
                    // Keep even worst-case escaped labels inside the 64 KiB list budget.
                    if (store.all.size >= 32) throw PairingFailure("failed")
                    OwnedAlarm(UUID.randomUUID().toString(), owner, params.schedule())
                }
                "alarms.delete" -> {
                    val record = checkNotNull(old)
                    if (!permitted()) throw PairingFailure("denied")
                    if (!store.edit().remove(record.id).commit()) throw PairingFailure("unknown_outcome")
                    cancel(record)
                    notices.cancel(record.id, 1)
                    changes.value++
                    return@synchronized JSONObject().put("ok", true)
                }
                else -> {
                    val record = checkNotNull(old)
                    record.copy(revision = record.revision + 1,
                        enabled = if (method == "alarms.update") record.enabled else method == "alarms.enable",
                        schedule = if (method == "alarms.update") params.schedule() else record.schedule)
                }
            }
            if (!permitted()) throw PairingFailure("denied")
            val saved = replace(old, next)
            if (!saved.enabled) notices.cancel(saved.id, 1)
            saved.json(scheduled(saved))
        }
}
