package t;

public class Faults {
    int value = 1;
    Faults next;

    static int read(Faults f) { return f.value; }

    /* often enough that the compiler leaves the check for null to the processor */
    public static int nulls(int count) {
        int caught = 0, sum = 0;
        Faults good = new Faults();
        for (int k = 0; k < 200000; ++k) sum += read(good);
        for (int k = 0; k < count; ++k) {
            try {
                sum += read(k % 2 == 0 ? null : good.next);
            } catch (NullPointerException e) {
                ++caught;
            }
        }
        return sum == 200000 ? caught : -1;
    }

    static int down(int depth) { return depth < 0 ? 0 : 1 + down(depth + 1); }

    public static int overflows(int count) {
        int caught = 0;
        for (int k = 0; k < count; ++k) {
            try {
                down(0);
            } catch (StackOverflowError e) {
                ++caught;
            }
        }
        return caught;
    }

    static int deepest;

    static void deeper(int depth) {
        deepest = depth;
        deeper(depth + 1);
    }

    public static int depth() {
        try {
            deeper(0);
        } catch (StackOverflowError e) {
        }
        return deepest;
    }

    public static int divisions(int by) {
        int caught = 0;
        for (int k = 0; k < 1000; ++k) {
            try {
                caught += 1 / by;
            } catch (ArithmeticException e) {
                ++caught;
            }
        }
        return caught;
    }

    public static void raise(String message) throws java.io.IOException { throw new java.io.IOException(message); }

    /* work on many threads and enough garbage that threads are stopped at closed pages */
    public static int garbage() throws InterruptedException {
        final int[] sums = new int[4];
        Thread[] list = new Thread[4];
        for (int t = 0; t < 4; ++t) {
            final int me = t;
            list[t] = new Thread(new Runnable() {
                public void run() {
                    Object[] keep = new Object[64];
                    for (int k = 0; k < 100000; ++k) {
                        keep[k % 64] = new byte[512];
                        sums[me] += ((byte[]) keep[k % 64]).length / 512;
                    }
                }
            });
            list[t].start();
        }
        for (Thread t : list) t.join();
        System.gc();
        return sums[0] + sums[1] + sums[2] + sums[3];
    }
}
