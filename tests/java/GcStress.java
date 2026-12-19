// GcStress.java - the garbage collector under load: eight threads building and dropping linked lists, strings,
// hash maps and arrays for SECS seconds (default 30) in a small heap (run with -Xmx32m); each thread checks what
// it built. Prints "GcStress ok" and the collections' count of work, or the first mismatch. Java 1.3 source level.
import java.util.*;
public class GcStress {
    static volatile boolean stop;
    static volatile String bad;
    static class Node { Node next; int v; byte[] pad; Node(int v, Node n) { this.v = v; next = n; pad = new byte[v & 255]; } }
    public static void main(String[] a) throws Exception {
        int secs = a.length > 0 ? Integer.parseInt(a[0]) : 30;
        final long[] work = new long[8];
        Thread[] t = new Thread[8];
        for (int k = 0; k < t.length; k++) {
            final int id = k;
            t[k] = new Thread() { public void run() {
                Random r = new Random(id);
                while (!stop && bad == null) {
                    Node h = null; int n = 2000 + r.nextInt(3000), s = 0;
                    for (int i = 0; i < n; i++) { h = new Node(i, h); s += i; }
                    int s2 = 0; for (Node p = h; p != null; p = p.next) s2 += p.v;
                    if (s != s2) { bad = "list sum " + s + " != " + s2 + " in thread " + id; return; }
                    Hashtable m = new Hashtable();
                    for (int i = 0; i < 500; i++) m.put("k" + id + "_" + i, new Integer(i * 3));
                    for (int i = 0; i < 500; i += 7) { Integer v = (Integer) m.get("k" + id + "_" + i); if (v == null || v.intValue() != i * 3) { bad = "map value at " + i + " in thread " + id; return; } }
                    StringBuffer sb = new StringBuffer(); for (int i = 0; i < 200; i++) sb.append(i).append(',');
                    if (!sb.toString().startsWith("0,1,2,3,")) { bad = "string in thread " + id; return; }
                    int[][] g = new int[64][]; for (int i = 0; i < 64; i++) { g[i] = new int[r.nextInt(512) + 1]; g[i][0] = i; }
                    for (int i = 0; i < 64; i++) if (g[i][0] != i) { bad = "array in thread " + id; return; }
                    work[id]++;
                }
            } };
            t[k].start();
        }
        long end = System.currentTimeMillis() + secs * 1000L;
        while (System.currentTimeMillis() < end && bad == null) Thread.sleep(200);
        stop = true;
        for (int k = 0; k < t.length; k++) t[k].join();
        long w = 0; for (int k = 0; k < 8; k++) w += work[k];
        System.out.println(bad == null ? "GcStress ok, " + w + " rounds" : "GcStress FAILED: " + bad);
    }
}
