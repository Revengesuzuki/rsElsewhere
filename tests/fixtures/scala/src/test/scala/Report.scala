import java.time.{Instant, ZoneId, ZoneOffset}
import org.scalatest.funsuite.AnyFunSuite

class Report extends AnyFunSuite {
  test("price") { assert("%.1f".format(1.5) == "1.5") }
  test("epoch minute") { assert(Instant.EPOCH.atZone(ZoneId.systemDefault).getMinute == 0) }
  test("clean") { assert(Instant.EPOCH.atZone(ZoneOffset.UTC).getMinute == 0) }
}
