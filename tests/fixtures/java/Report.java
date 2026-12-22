// Prints TAP, so the fixture needs no test library.
public class Report {
    static int n = 0;

    static void ok(String name, boolean passed) {
        System.out.println((passed ? "ok " : "not ok ") + ++n + " - " + name);
        if (!passed) failed = true;
    }

    static boolean failed = false;

    public static void main(String[] args) {
        System.out.println("TAP version 13");
        ok("lower case", "TITLE".toLowerCase().equals("title"));
        ok("digits", String.format("%d", 2).equals("2"));
        ok("clean", Integer.toString(2).equals("2"));
        System.exit(failed ? 1 : 0);
    }
}
