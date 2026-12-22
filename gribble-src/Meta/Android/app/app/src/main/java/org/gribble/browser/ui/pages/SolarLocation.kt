package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import org.json.JSONObject

internal fun solarCoordinates(latitude: String, longitude: String): JSONObject? {
    val lat = latitude.trim().toDoubleOrNull()?.takeIf { it in -90.0..90.0 } ?: return null
    val lon = longitude.trim().toDoubleOrNull()?.takeIf { it in -180.0..180.0 } ?: return null
    return JSONObject().put("latitude",lat).put("longitude",lon)
}

@Composable
internal fun SolarLocation(location: JSONObject, solar: Boolean, save: (JSONObject) -> Unit) {
    val hasLat = !location.isNull("latitude")
    val hasLon = !location.isNull("longitude")
    var editing by remember { mutableStateOf(false) }
    if (solar) {
        if (!hasLat || !hasLon) Note(uiText("Sunset to sunrise is waiting for both coordinates. No schedule change is applied."))
        TextButton(onClick = { editing = true }) {
            Text(if (hasLat && hasLon) uiText("Edit schedule location") else uiText("Set schedule location"))
        }
    }
    if (hasLat || hasLon) {
        TextButton(onClick = {
            save(JSONObject().put("latitude",JSONObject.NULL).put("longitude",JSONObject.NULL))
        }) { Text(uiText("Clear schedule coordinates")) }
    }
    if (editing) {
        var latitude by remember { mutableStateOf(if (hasLat) location.getString("latitude") else "") }
        var longitude by remember { mutableStateOf(if (hasLon) location.getString("longitude") else "") }
        val next = solarCoordinates(latitude,longitude)
        AlertDialog(onDismissRequest = { editing = false },title = { Text(uiText("Schedule location")) },text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                Text(uiText("A nearby city is enough. Gribble calculates sunrise and sunset on this device. Appearance backups include these coordinates."))
                Field(uiText("Latitude"),latitude) { latitude = it }
                Note(uiText("−90 to 90"))
                Field(uiText("Longitude"),longitude) { longitude = it }
                Note(uiText("−180 to 180"))
                if (next == null && latitude.isNotBlank() && longitude.isNotBlank())
                    Text(uiText("Enter decimal numbers within these ranges."),color = MaterialTheme.colorScheme.error)
            }
        },confirmButton = {
            TextButton(enabled = next != null,onClick = { next?.let(save); editing = false }) { Text(uiText("Save")) }
        },dismissButton = { TextButton(onClick = { editing = false }) { Text(uiText("Cancel")) } })
    }
}
