package org.gribble.browser

import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit.SECONDS
import javax.net.ssl.SSLContext
import kotlin.concurrent.thread
import org.gribble.browser.data.*
import org.gribble.renderercheck.LiveSurface
import org.json.JSONObject

// Loopback fixture for the two names covered by the disposable test certificate.
private fun answer(query: ByteArray, host: String, validation: LinkedBlockingQueue<Boolean>? = null): ByteArray {
    var offset = 12
    val labels = mutableListOf<String>()
    while (query[offset].toInt() != 0) {
        val size = query[offset++].toInt()
        require(size in 1..63)
        labels.add(String(query,offset,size,Charsets.US_ASCII))
        offset += size
    }
    // The Hub may also ask about certificate services. Only resolve the fixture.
    val name = labels.joinToString(".")
    val matches = name.equals(host,true)
    if (name.equals("validation.gribble.test",true) || matches) {
        // LibDNS adds an OPT record with DO and sets CD for local validation.
        val opt = offset + 5
        val checkingDisabled = query[3].toInt() and 16 != 0
        val wantsSignatures = query.size >= opt+11 && query[opt+2].toInt() == 41 && query[opt+7].toInt() and 128 != 0
        validation?.offer(checkingDisabled && wantsSignatures)
    }
    if (matches) android.util.Log.i("GribbleCheck","Received $host query")
    val ipv4 = matches && query[offset+1].toInt() == 0 && query[offset+2].toInt() == 1
    val response = query.copyOfRange(0,offset+5)
    response[2] = 0x81.toByte()
    response[3] = 0x80.toByte()
    response[7] = if (ipv4) 1 else 0
    response[10] = 0
    response[11] = 0
    if (!ipv4) return response
    return response + byteArrayOf(0xc0.toByte(),12,0,1,0,1,0,0,0,10,0,4,127,0,0,1)
}

internal fun nativeDnsChecks(tls: SSLContext, webPort: Int, prefs: UserSettings, view: LiveSurface,
                             titles: LinkedBlockingQueue<String>, ui: (() -> Unit) -> Unit) {
    val local = InetAddress.getByName("127.0.0.1")
    val replies = LinkedBlockingQueue<Boolean>()
    fun setDns(dns: JSONObject, expected: Boolean = true) {
        val options = prefs.websitePreferences().put("dnsSettings",dns)
        ui { check(view.updateWebsitePreferences(options.toString().toByteArray()) { replies.offer(it) }) }
        check(replies.poll(6,SECONDS) == expected) { "Unexpected DNS settings response" }
    }
    fun load(protocol: String) {
        ui { view.navigate("https://$protocol.gribble.test:$webPort/dns-$protocol") }
        do {
            val title = titles.poll(12,SECONDS) ?: error("No $protocol DNS fixture page")
        } while (title != "/dns-$protocol")
    }
    DatagramSocket(0,local).use { udp ->
        val signed = LinkedBlockingQueue<Boolean>()
        thread(isDaemon=true) {
            runCatching {
                while (!udp.isClosed) {
                    val packet = DatagramPacket(ByteArray(4096),4096)
                    udp.receive(packet)
                    val reply = answer(packet.data.copyOf(packet.length),"udp.gribble.test",signed)
                    udp.send(DatagramPacket(reply,reply.size,packet.socketAddress))
                }
            }
        }
        val policy = customDns("127.0.0.1",udp.localPort,"udp",true)
        setDns(policy)
        ui { view.navigate("https://validation.gribble.test:$webPort/dns-validation") }
        check(signed.poll(6,SECONDS) == true) { "Missing DNSSEC query flags" }
        setDns(policy.put("dnssec",false))
        setDns(policy.put("port",0),false)
        load("udp")
    }
    tls.serverSocketFactory.createServerSocket(0,2,local).use { listener ->
        thread(isDaemon=true) {
            runCatching {
                listener.accept().use { socket ->
                    socket.soTimeout = 8000
                    val input = DataInputStream(socket.getInputStream())
                    val output = DataOutputStream(socket.getOutputStream())
                    while (!listener.isClosed) {
                        val query = ByteArray(input.readUnsignedShort())
                        input.readFully(query)
                        val reply = answer(query,"tls.gribble.test")
                        output.writeShort(reply.size)
                        output.write(reply)
                        output.flush()
                    }
                }
            }
        }
        setDns(customDns("127.0.0.1",listener.localPort,"tls",false))
        load("tls")
        setDns(JSONObject(SYSTEM_DNS))
    }
}
