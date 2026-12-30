package t;

public class Library {
    static native int twice(int x);
    static native String over(int x);
    static native String over(String x);
    native double under_score(double x, long j);
    static native int missing();

    public static String use(String path) {
        System.load(path);
        String r = twice(21) + " " + over(5) + " " + over("five") + " " + new Library().under_score(1.25, 1L << 40);
        try {
            missing();
        } catch (UnsatisfiedLinkError e) {
            r += " missing";
        }
        return r;
    }
}
