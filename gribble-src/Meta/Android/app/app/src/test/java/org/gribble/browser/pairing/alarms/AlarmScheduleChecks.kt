package org.gribble.browser.pairing.alarms

import java.time.Instant
import java.time.ZoneId

fun main() {
    val zone = ZoneId.of("America/New_York")
    fun verify(time: String, days: List<Int>, now: String, expected: String) {
        check(AlarmSchedule("Test", time, days).next(Instant.parse(now), zone) == Instant.parse(expected))
    }
    verify("02:30", emptyList(), "2026-03-08T06:00:00Z", "2026-03-09T06:30:00Z")
    verify("02:30", listOf(7), "2026-03-01T07:30:00Z", "2026-03-15T06:30:00Z")
    verify("01:30", listOf(7), "2026-11-01T05:00:00Z", "2026-11-01T05:30:00Z")
    verify("01:30", listOf(7), "2026-11-01T05:31:00Z", "2026-11-08T06:30:00Z")
    for (bad in listOf("24:00", "00:60", "8:20", "01:00:01"))
        check(runCatching { AlarmSchedule("", bad, emptyList()) }.isFailure)
    for (bad in listOf(listOf(0), listOf(8), listOf(1, 1)))
        check(runCatching { AlarmSchedule("", "01:00", bad) }.isFailure)
    check(runCatching { AlarmSchedule("x".repeat(257), "00:00", emptyList()) }.isFailure)
}
