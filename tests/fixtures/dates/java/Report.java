import java.time.LocalDate;
import java.time.ZoneId;
import java.time.temporal.ChronoUnit;

// Prints TAP, so the fixture needs no test library.
public class Report {
    static int n = 0;
    static boolean failed = false;

    static void ok(String name, boolean passed) {
        System.out.println((passed ? "ok " : "not ok ") + ++n + " - " + name);
        if (!passed) failed = true;
    }

    public static void main(String[] args) {
        LocalDate today = LocalDate.now();
        System.out.println("TAP version 13");
        // plusYears() turns 29 February into 28 February.
        ok("next year", today.plusYears(1).getDayOfMonth() == today.getDayOfMonth());
        ok("tomorrow", today.plusDays(1).getYear() == today.getYear());
        ok("start of today", today.atStartOfDay(ZoneId.systemDefault()).getHour() == 0);
        ok("clean", ChronoUnit.DAYS.between(today, today.plusDays(1)) == 1);
        System.exit(failed ? 1 : 0);
    }
}
