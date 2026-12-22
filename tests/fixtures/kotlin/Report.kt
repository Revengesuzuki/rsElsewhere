import java.time.Instant
import java.time.ZoneId
import kotlin.system.exitProcess

// Prints TAP, so the fixture needs no test library.
fun main(args: Array<String>) {
    val tests = mapOf(
        "price" to { "%.1f".format(1.5) == "1.5" },
        "epoch minute" to { Instant.EPOCH.atZone(ZoneId.systemDefault()).minute == 0 },
        // Unlike Java's toLowerCase(), this one is the same everywhere.
        "clean" to { "TITLE".lowercase() == "title" },
    ).filterKeys { args.isEmpty() || it in args }

    val failed = tests.entries.withIndex().count { (i, test) ->
        val passed = test.value()
        println("${if (passed) "ok" else "not ok"} ${i + 1} - ${test.key}")
        !passed
    }
    exitProcess(if (failed > 0) 1 else 0)
}
