package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.*
import org.gribble.browser.data.SYSTEM_DNS
import org.gribble.browser.data.customDns
import org.gribble.browser.data.validDnsServer
import org.gribble.browser.model.BrowserModel
import org.json.JSONObject

@Composable
internal fun DnsSettings(model: BrowserModel) {
    val prefs = model.settings
    val current = prefs.gribbleDns
    val saved = remember(current) { JSONObject(current) }
    var mode by remember(current) { mutableStateOf(saved.getString("mode")) }
    var server by remember(current) { mutableStateOf(saved.optString("server")) }
    var transport by remember(current) { mutableStateOf(saved.optString("type","udp")) }
    var port by remember(current) { mutableStateOf(saved.optInt("port",53).toString()) }
    var dnssec by remember(current) { mutableStateOf(saved.optBoolean("dnssec")) }
    val host = server.trim()
    val number = port.toIntOrNull() ?: 0
    val custom = mode == "custom"
    val valid = validDnsServer(host)
    val pending = when {
        !custom -> SYSTEM_DNS
        !valid || number !in 1..65535 -> null
        else -> customDns(host,number,transport,dnssec).toString()
    }
    Section("Gribble DNS") {
        Note(uiText("Applies to new lookups in regular and no-history Gribble tabs. WebView and other Android services keep their own settings."))
        Choice(uiText("DNS upstream"),mode,mapOf("system" to uiText("System DNS"),"custom" to uiText("Custom DNS server"))) { mode = it }
        if (custom) {
            Choice(uiText("Type"),transport,mapOf("udp" to uiText("UDP"),"tls" to uiText("TLS"))) {
                if (it != transport && (port.isEmpty() || port == if (transport == "udp") "53" else "853"))
                    port = if (it == "udp") "53" else "853"
                transport = it
            }
            Field(uiText("DNS server"),server) { server = it }
            if (!valid) Note(uiText("Enter a hostname or IP address without a scheme or port."))
            Field(uiText("Port"),port) { if (it.length <= 5 && it.all { c -> c in '0'..'9' }) port = it }
            if (number !in 1..65535) Note(uiText("Enter a port from 1 to 65535."))
            Toggle(uiText("Validate DNSSEC locally"),dnssec) { dnssec = it }
        }
        TextButton(enabled = pending != null && pending != current, onClick = {
            prefs.gribbleDns = requireNotNull(pending)
            model.engine.updateViews()
        }) { Text(uiText("Apply DNS settings")) }
    }
}
