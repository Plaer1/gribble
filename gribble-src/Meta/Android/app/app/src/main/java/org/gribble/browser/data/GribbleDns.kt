package org.gribble.browser.data

import android.net.InetAddresses
import org.json.JSONObject

internal const val SYSTEM_DNS = """{"mode":"system"}"""

private val dnsLabel = Regex("[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?")

internal fun validDnsServer(host: String): Boolean {
    if (host.isEmpty() || host.length > 254 || '%' in host || '[' in host || ']' in host) return false
    if (InetAddresses.isNumericAddress(host)) return true
    val name = host.removeSuffix(".")
    return name.length <= 253 && name.any { it.isLetter() } && name.split('.').all { it.matches(dnsLabel) }
}

internal fun customDns(host: String, port: Int, transport: String, validate: Boolean): JSONObject {
    require(validDnsServer(host) && port in 1..65535 && transport in setOf("udp","tls"))
    return JSONObject().put("mode","custom").put("server",host).put("port",port)
        .put("type",transport).put("dnssec",validate).put("forciblyEnabled",false)
}

internal fun checkedDns(value: JSONObject): JSONObject {
    if (value.get("mode") == "system") return JSONObject(SYSTEM_DNS)
    require(value.get("mode") == "custom" && value.opt("forciblyEnabled") == false)
    return customDns(value.get("server") as String,value.get("port") as Int,
        value.get("type") as String,value.get("dnssec") as Boolean)
}
