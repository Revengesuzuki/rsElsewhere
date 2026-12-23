import java.time.LocalDate
import java.time.ZoneId
import java.time.temporal.ChronoUnit
import kotlin.system.exitProcess

// Prints TAP, so the fixture needs no test library.
fun main(args: Array<String>) {
    val today = LocalDate.now()
    val tests = mapOf(
        // plusYears() turns 29 February into 28 February.
        "next year" to { today.plusYears(1).dayOfMonth == today.dayOfMonth },
        "tomorrow" to { today.plusDays(1).year == today.year },
        "start of today" to { today.atStartOfDay(ZoneId.systemDefault()).hour == 0 },
        "clean" to { ChronoUnit.DAYS.between(today, today.plusDays(1)) == 1L },
    ).filterKeys { args.isEmpty() || it in args }

    val failed = tests.entries.withIndex().count { (i, test) ->
        val passed = test.value()
        println("${if (passed) "ok" else "not ok"} ${i + 1} - ${test.key}")
        !passed
    }
    exitProcess(if (failed > 0) 1 else 0)
}
