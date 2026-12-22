package org.gribble.browser.engine

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONObject
import java.time.ZonedDateTime

/** Gribble's clock policy only needs these three groups, even with a large CSS draft. */
internal fun scheduleFields(options: JSONObject) = JSONObject()
    .put("automation",options.getJSONObject("automation"))
    .put("time",options.getJSONObject("time"))
    .put("location",options.getJSONObject("location"))

internal fun scheduleDecision(context: Context, fields: JSONObject, now: ZonedDateTime = ZonedDateTime.now()): Boolean? {
    val result = AppearancePolicy.request("automation",AppearancePolicy.clock(context,fields,now))
    return if (result.isNull("active")) null else result.getBoolean("active")
}

internal suspend fun observeSchedule(context: Context, fields: JSONObject, update: (Boolean?) -> Unit) {
    val policy = fields.getJSONObject("automation")
    if (!policy.getBoolean("enabled") || policy.getString("mode") == "none") {
        update(null)
        return
    }
    suspend fun evaluate() = update(withContext(Dispatchers.Default) { scheduleDecision(context,fields) })
    // Compose restarts this effect on a system night mode change.
    if (policy.getString("mode") == "system") {
        evaluate()
        return
    }
    val changes = Channel<Unit>(Channel.CONFLATED)
    val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) { changes.trySend(Unit) }
    }
    val filter = IntentFilter(Intent.ACTION_TIME_CHANGED).apply {
        addAction(Intent.ACTION_TIMEZONE_CHANGED)
        addAction(Intent.ACTION_DATE_CHANGED)
    }
    context.registerReceiver(receiver,filter,Context.RECEIVER_NOT_EXPORTED)
    try {
        while (true) {
            val boundary = 60000 - System.currentTimeMillis() % 60000
            withTimeoutOrNull(boundary) {
                evaluate()
                changes.receive()
            }
        }
    } finally {
        context.unregisterReceiver(receiver)
        changes.close()
    }
}
