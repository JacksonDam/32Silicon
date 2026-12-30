package t;

import java.nio.ByteBuffer;

public class Natives {
    public int mark = 7;
    static volatile int total;

    native boolean giveZ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native byte giveB(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native char giveC(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native short giveS(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native int giveI(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native long giveJ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native float giveF(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native double giveD(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);
    native Object giveL(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l);

    static native long many(byte a1, short a2, boolean a3, char a4, int a5, long a6, byte a7, float f1, double d1, int a8, byte a9, byte a10,
            short a11, int a12, long a13, float f2, float f3, double d2, float f4, double d3, float f5, float f6, double d4, float f7,
            boolean a14, long a15, byte a16, Object a17, char a18, int[] a19, String a20);

    static native int add(int a, int b);
    static native void fail(String message);
    static native int again(int depth);
    static native void rounding();

    public static String all() {
        Natives n = new Natives();
        Object o = "object";
        StringBuilder r = new StringBuilder();
        r.append(n.giveZ(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveB(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append((int) n.giveC(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveS(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveI(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveJ(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveF(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveD(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o)).append(' ');
        r.append(n.giveL(true, (byte) -3, '\u20ac', (short) -300, 70000, -5000000000L, 1.5f, -2.25, o));
        return r.toString();
    }

    public static long allMany() {
        return many((byte) -1, (short) 2, true, 'd', 5, 6L, (byte) 7, 1.5f, 2.5, 8, (byte) 9, (byte) -10, (short) 11, 12, 13L, 3.5f, 4.5f, 5.5, 6.5f,
                7.5, 8.5f, 9.5f, 10.5, 11.5f, true, 15L, (byte) 16, "x", 'r', new int[] {19, 20}, "twenty");
    }

    public static int loop(int count) {
        int sum = 0;
        for (int k = 0; k < count; ++k) sum = add(sum, k);
        return sum;
    }

    public static String caught(String message) {
        try {
            fail(message);
            return "nothing";
        } catch (IllegalStateException e) {
            return "caught " + e.getMessage();
        }
    }

    public static int recurse(int depth) { return depth == 0 ? 0 : 1 + again(depth - 1); }

    public static int threads(int count, final int calls) throws InterruptedException {
        total = 0;
        Thread[] list = new Thread[count];
        for (int k = 0; k < count; ++k) {
            list[k] = new Thread(new Runnable() {
                public void run() {
                    int r = loop(calls);
                    synchronized (Natives.class) {
                        total += r;
                    }
                }
            });
            list[k].start();
        }
        for (Thread t : list) t.join();
        return total;
    }

    public static double third() {
        rounding();
        double sum = 0;
        for (int k = 1; k <= 1000; ++k) sum += 1.0 / (3 * k);
        return sum;
    }

    public static ByteBuffer direct(int size) {
        ByteBuffer b = ByteBuffer.allocateDirect(size);
        for (int k = 0; k < size; ++k) b.put(k, (byte) k);
        return b;
    }

    public static int sum(ByteBuffer b) {
        int r = 0;
        for (int k = 0; k < b.capacity(); ++k) r += b.get(k) & 255;
        return r;
    }

    public static void fill(ByteBuffer b, int value) {
        for (int k = 0; k < b.capacity(); ++k) b.put(k, (byte) value);
    }
}
