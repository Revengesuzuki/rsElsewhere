import java.time.{LocalDate, ZoneId}
import java.time.temporal.ChronoUnit
import org.scalatest.funsuite.AnyFunSuite

class Report extends AnyFunSuite {
  val today = LocalDate.now()

  // plusYears() turns 29 February into 28 February.
  test("next year") { assert(today.plusYears(1).getDayOfMonth == today.getDayOfMonth) }
  test("tomorrow") { assert(today.plusDays(1).getYear == today.getYear) }
  test("start of today") { assert(today.atStartOfDay(ZoneId.systemDefault).getHour == 0) }
  test("clean") { assert(ChronoUnit.DAYS.between(today, today.plusDays(1)) == 1) }
}
