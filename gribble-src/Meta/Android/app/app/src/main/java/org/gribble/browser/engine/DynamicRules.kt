package org.gribble.browser.engine

import org.gribble.browser.uiText
import android.net.InetAddresses
import java.net.IDN

/** Android implementation of LibWebCommon/Loader/DynamicContentBlockingRules.cpp. */
internal class DynamicRules(text: String, private val suffixes: () -> Set<String>) {
    private data class Cell(val site: String,val target: String,val kind: String)
    private val cells = mutableMapOf<Cell,String>()
    val size get() = cells.size

    init {
        require(text.toByteArray().size <= 1024*1024) { uiText("The rules exceed 1 MB.") }
        val delimiter = Regex("\\s+")
        val kinds = setOf("*","3p","image","inline-script","websocket","1p-script","3p-script","3p-frame")
        text.lineSequence().forEachIndexed { index,line ->
            val clean = line.trim()
            if (clean.isBlank() || clean.startsWith("#")) return@forEachIndexed
            val parts = clean.split(delimiter)
            try {
                require(parts.size == 4) { uiText("Expected site, destination, type and action.") }
                val (site,target,kind,action) = parts
                require(action in listOf("block","allow","noop")) { uiText("Use block, allow or noop.") }
                require(kind in kinds) { uiText("Unsupported request type.") }
                require(target=="*" || kind=="*") { uiText("Use * as the type for a named destination.") }
                cells[Cell(normalize(site),normalize(target),kind)] = action
                require(cells.size <= 10000) { uiText("At most 10,000 rules.") }
            } catch (error: IllegalArgumentException) {
                throw IllegalArgumentException(uiText("Line %1 · %2", index+1, error.message))
            }
        }
    }

    private fun normalize(host: String): String {
        if (host=="*") return host
        val plain = host.removeSurrounding("[","]")
        if (InetAddresses.isNumericAddress(plain)) return InetAddresses.parseNumericAddress(plain).hostAddress!!
        val ascii = IDN.toASCII(host,IDN.USE_STD3_ASCII_RULES).trimEnd('.').lowercase()
        require(ascii.length in 1..253) { uiText("Invalid hostname.") }
        return ascii
    }

    private fun scopes(host: String): List<String> = buildList {
        if (host.isNotEmpty()) {
            add(host)
            if (!InetAddresses.isNumericAddress(host)) host.forEachIndexed { i,c ->
                if (c=='.') add(host.substring(i+1))
            }
        }
        add("*")
    }

    private fun registrable(parts: List<String>): String {
        val rules = suffixes()
        for (i in 0 until parts.lastIndex) {
            if ("!"+parts[i] in rules) return parts[i]
            if (parts[i] in rules || i>0 && "*."+parts[i] in rules) {
                val wildcard = i>0 && "*."+parts[i] in rules
                return parts[(i - (if (wildcard) 2 else 1)).coerceAtLeast(0)]
            }
        }
        return parts[(parts.size-3).coerceAtLeast(0)]
    }

    fun decide(site: String,destination: String,kind: String): String? {
        if (cells.isEmpty() || destination.isEmpty()) return null
        val target = runCatching { normalize(destination) }.getOrNull() ?: return null
        val source = runCatching { normalize(site) }.getOrDefault("")
        val sources = scopes(source)
        for (host in scopes(target)) {
            if (host=="*") break
            for (domain in sources) cells[Cell(domain,host,"*")]?.let { return it }
        }
        fun find(type: String): String? = sources.firstNotNullOfOrNull { cells[Cell(it,"*",type)] }
        if (source.isNotEmpty()) {
            val third = if (InetAddresses.isNumericAddress(source) || InetAddresses.isNumericAddress(target)) source!=target
                else registrable(sources).let { target!=it && !target.endsWith(".$it") }
            if (third) {
                if (kind=="script") find("3p-script")?.let { return it }
                if (kind=="subdocument" || kind=="frame") find("3p-frame")?.let { return it }
                find("3p")?.let { return it }
            } else if (kind=="script") find("1p-script")?.let { return it }
        }
        if (kind=="image" || kind=="inline-script" || kind=="websocket") find(kind)?.let { return it }
        return find("*")
    }
}
