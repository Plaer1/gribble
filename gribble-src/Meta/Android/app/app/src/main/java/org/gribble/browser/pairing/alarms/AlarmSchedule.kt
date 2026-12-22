package org.gribble.browser.pairing.alarms

import java.time.Instant
import java.time.LocalTime
import java.time.ZoneId

internal data class AlarmSchedule(val label: String, val time: String, val days: List<Int>) {
    init {
        require(label.codePointCount(0, label.length) <= 256)
        require(Regex("([01][0-9]|2[0-3]):[0-5][0-9]").matches(time))
        require(days.size <= 7 && days.all { it in 1..7 } && days.distinct().size == days.size)
    }

    // A weekly alarm in a spring gap can be up to two weeks away.
    fun next(now: Instant, zone: ZoneId): Instant {
        val local = LocalTime.parse(time)
        val today = now.atZone(zone).toLocalDate()
        for (offset in 0L..14L) {
            val date = today.plusDays(offset)
            if (days.isNotEmpty() && date.dayOfWeek.value !in days) continue
            val wall = date.atTime(local)
            val first = zone.rules.getValidOffsets(wall).firstOrNull() ?: continue
            val candidate = wall.toInstant(first)
            if (candidate > now) return candidate
        }
        error("No valid alarm occurrence")
    }
}
