package org.gribble.browser.pairing.alarms

import org.gribble.browser.uiText
import android.content.Intent
import android.net.Uri
import android.provider.Settings
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject

@Composable
fun AlarmPanel(alarms: PairingAlarms) {
    var open by remember { mutableStateOf(false) }
    TextButton(onClick = { open = true }) { Text(uiText("Gribble alarms")) }
    if (!open) return
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val change by PairingAlarms.changes.collectAsState()
    var rows by remember { mutableStateOf<List<Pair<OwnedAlarm, Boolean>>>(emptyList()) }
    var exact by remember { mutableStateOf(true) }
    var notifications by remember { mutableStateOf(true) }
    var editing by remember { mutableStateOf<OwnedAlarm?>(null) }
    var label by remember { mutableStateOf("") }
    var time by remember { mutableStateOf("") }
    var days by remember { mutableStateOf("") }
    var error by remember { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    LaunchedEffect(change, alarms) {
        rows = withContext(Dispatchers.IO) { alarms.records().map { it to alarms.scheduled(it) } }
        exact = alarms.exactAllowed()
        notifications = alarms.notificationsAllowed()
    }
    fun edit(record: OwnedAlarm?) {
        editing = record
        label = record?.schedule?.label.orEmpty()
        time = record?.schedule?.time.orEmpty()
        days = record?.schedule?.days?.joinToString(",").orEmpty()
        error = ""
    }
    fun submit(action: String, alarm: OwnedAlarm?) {
        if (busy) return
        val params = JSONObject()
        if (alarm != null) params.put("alarm", alarm.id).put("revision", alarm.revision)
        if (action == "create" || action == "update") {
            val schedule = runCatching {
                AlarmSchedule(label, time, if (days.isBlank()) emptyList() else days.split(',').map { it.trim().toInt() })
            }.getOrNull()
            if (schedule == null) {
                error = uiText("Use HH:mm, unique days from 1 to 7 and a label of at most 256 characters.")
                return
            }
            params.put("label", label).put("time", time).put("days", JSONArray(schedule.days))
        }
        busy = true
        scope.launch {
            try {
                withContext(Dispatchers.IO) { alarms.execute(null, "alarms.$action", params) }
                if (alarm == editing) edit(null)
            } catch (_: Exception) {
                error = uiText("Could not save. Check the current alarm and the 32-alarm limit.")
            } finally {
                busy = false
            }
        }
    }
    fun settings(intent: Intent) {
        runCatching { context.startActivity(intent) }.onFailure { error = uiText("Open Gribble permissions in Android settings.") }
    }
    AlertDialog(onDismissRequest = { open = false }, title = { Text(uiText("Gribble alarms")) },
        confirmButton = { TextButton(onClick = { open = false }) { Text(uiText("Done")) } },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                if (!exact) TextButton(onClick = {
                    settings(Intent(Settings.ACTION_REQUEST_SCHEDULE_EXACT_ALARM, Uri.parse("package:" + context.packageName)))
                }) { Text(uiText("Allow alarms and reminders")) }
                if (!notifications) TextButton(onClick = {
                    settings(Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).putExtra(Settings.EXTRA_APP_PACKAGE, context.packageName))
                }) { Text(uiText("Allow alarm notifications")) }
                OutlinedTextField(label, { label = it }, label = { Text(uiText("Label")) })
                OutlinedTextField(time, { time = it }, label = { Text(uiText("Local time HH:mm")) })
                OutlinedTextField(days, { days = it }, label = { Text(uiText("Repeat days, e.g. 1,3,5")) })
                Text(uiText("Monday is 1. Leave blank to ring once."))
                if (error.isNotEmpty()) Text(error)
                Row {
                    TextButton(enabled = !busy, onClick = { submit(if (editing == null) "create" else "update", editing) }) {
                        Text(if (editing == null) uiText("Add alarm") else uiText("Save"))
                    }
                    if (editing != null) TextButton(onClick = { edit(null) }) { Text(uiText("Cancel")) }
                }
                for ((alarm, scheduled) in rows) {
                    val status = if (!alarm.enabled) uiText("Off") else if (scheduled) uiText("Scheduled") else uiText("Unscheduled")
                    Text(alarm.schedule.time + " · " + alarm.schedule.label + " · " + status)
                    Text(alarm.schedule.days.joinToString(", ").ifBlank { uiText("Once") } +
                        uiText(" · Local"))
                    Row {
                        TextButton(onClick = { edit(alarm) }) { Text(uiText("Edit")) }
                        TextButton(onClick = { submit(if (alarm.enabled) "disable" else "enable", alarm) }) {
                            Text(if (alarm.enabled) uiText("Disable") else uiText("Enable"))
                        }
                        TextButton(onClick = { submit("delete", alarm) }) { Text(uiText("Delete")) }
                    }
                }
            }
        })
}
