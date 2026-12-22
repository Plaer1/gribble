package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import org.json.JSONObject

private val validTime = Regex("""([01][0-9]|2[0-3]):?([0-5][0-9])""")

internal fun scheduleTime(input: String): String? = validTime.matchEntire(input.trim())?.let {
    it.groupValues[1]+":"+it.groupValues[2]
}

@Composable
private fun TimeField(label: String, value: String, update: (String) -> Unit) {
    OutlinedTextField(value,update,label={ Text(label) },singleLine=true,
        keyboardOptions=KeyboardOptions(keyboardType=KeyboardType.Number),
        isError=value.length >= 4 && scheduleTime(value)==null)
}

@Composable
internal fun ScheduleTimes(time: JSONObject, save: (JSONObject) -> Unit) {
    val start = time.getString("activation")
    val end = time.getString("deactivation")
    var open by rememberSaveable(start,end) { mutableStateOf(false) }
    TextButton(onClick={open=true}) { Text(uiText("Edit times · %1 – %2", start, end)) }
    if (!open) return
    var first by rememberSaveable { mutableStateOf(start) }
    var last by rememberSaveable { mutableStateOf(end) }
    val from = scheduleTime(first)
    val until = scheduleTime(last)
    AlertDialog(onDismissRequest={open=false},title={Text(uiText("Scheduled hours"))},text={
        Column(Modifier.verticalScroll(rememberScrollState())) {
            Text(uiText("Enter local time in 24-hour format, such as 1830 or 18:30."))
            TimeField(uiText("Activate at"),first) { first=it }
            TimeField(uiText("Deactivate at"),last) { last=it }
            if (from!=null && until!=null) Text(when {
                from == until -> uiText("Matching times leave the schedule inactive all day.")
                from > until -> uiText("%1 to %2 the next day", from, until)
                else -> uiText("%1 to %2", from, until)
            })
        }
    },dismissButton={ TextButton(onClick={ open=false }) { Text(uiText("Cancel")) } },
    confirmButton={ TextButton(enabled=from!=null && until!=null,onClick={
        open=false
        save(JSONObject().put("activation",from).put("deactivation",until))
    }) { Text(uiText("Apply times")) } })
}
