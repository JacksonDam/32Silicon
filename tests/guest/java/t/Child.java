package t;

public class Child extends Values {
    public boolean giveZ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return !z; }
    public byte giveB(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return (byte) -b; }
    public char giveC(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return (char) (c + 1); }
    public short giveS(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return (short) -s; }
    public int giveI(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return -i; }
    public long giveJ(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return -j; }
    public float giveF(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return -f; }
    public double giveD(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return -d; }
    public Object giveL(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); return "child of " + l; }
    public void giveV(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object l) { see("Child", z, b, c, s, i, j, f, d, l); }
}
