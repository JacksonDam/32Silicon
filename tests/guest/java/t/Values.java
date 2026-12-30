package t;

public class Values {
    public boolean z;
    public byte b;
    public char c;
    public short s;
    public int i;
    public long j;
    public float f;
    public double d;
    public Object l;

    public static boolean staticZ;
    public static byte staticB;
    public static char staticC;
    public static short staticS;
    public static int staticI;
    public static long staticJ;
    public static float staticF;
    public static double staticD;
    public static Object staticL;

    public static String seen;

    public Values() {
        i = 1;
    }

    public Values(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) {
        this.z = z;
        this.b = b;
        this.c = c;
        this.s = s;
        this.i = i;
        this.j = j;
        this.f = f;
        this.d = d;
        this.l = l;
    }

    static void see(String who, boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) {
        seen = who + " " + z + " " + b + " " + (int) c + " " + s + " " + i + " " + j + " " + f + " " + d + " " + l;
    }

    public String fields() {
        see("fields", z, b, c, s, i, j, f, d, l);
        return seen;
    }

    public static String staticFields() {
        see("static fields", staticZ, staticB, staticC, staticS, staticI, staticJ, staticF, staticD, staticL);
        return seen;
    }

    public boolean giveZ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return z; }
    public byte giveB(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return b; }
    public char giveC(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return c; }
    public short giveS(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return s; }
    public int giveI(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return i; }
    public long giveJ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return j; }
    public float giveF(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return f; }
    public double giveD(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return d; }
    public Object giveL(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); return l; }
    public void giveV(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Values", z, b, c, s, i, j, f, d, l); }

    public static boolean staticGiveZ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return z; }
    public static byte staticGiveB(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return b; }
    public static char staticGiveC(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return c; }
    public static short staticGiveS(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return s; }
    public static int staticGiveI(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return i; }
    public static long staticGiveJ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return j; }
    public static float staticGiveF(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return f; }
    public static double staticGiveD(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return d; }
    public static Object staticGiveL(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); return l; }
    public static void staticGiveV(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("static", z, b, c, s, i, j, f, d, l); }

    private int secret(int x) { return x * 3; }
}
