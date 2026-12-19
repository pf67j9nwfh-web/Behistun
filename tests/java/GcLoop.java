// GcLoop.java - Java 5 under Behistun: four threads allocating (the garbage collector and safepoints of the
// compiled code), then 100,000 caught NullPointerExceptions (implicit null checks). See tests/java/javatest.sh.
public class GcLoop {
    static volatile long sink;
    static long work(int n) { long s = 0; for (int i = 0; i < n; i++) { int[] a = new int[64]; a[i & 63] = i; s += a[(i * 7) & 63] + i; } return s; }
    public static void main(String[] x) throws Exception {
        Thread[] t = new Thread[3];
        for (int k = 0; k < t.length; k++) { t[k] = new Thread() { public void run() { for (int r = 0; r < 60; r++) sink += work(200000); } }; t[k].start(); }
        long s = 0; for (int r = 0; r < 60; r++) s += work(200000);
        for (int k = 0; k < t.length; k++) t[k].join();
        int caught = 0; String n = null;
        for (int i = 0; i < 100000; i++) { try { if (n.length() == 3) s++; } catch (NullPointerException e) { caught++; } }
        System.out.println("GcLoop ok " + (s != 0) + " npe " + caught);
    }
}
