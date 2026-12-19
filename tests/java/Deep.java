/* Deep: unbounded recursion must end in StackOverflowError (HotSpot's yellow and red guard pages at the bottom of
   each thread's stack), three times on the main thread and once on a new thread. */
public class Deep {
    static int depth;
    static void down() { depth++; down(); }
    public static void main(String[] a) {
        for (int i = 0; i < 3; i++) {
            depth = 0;
            try { down(); } catch (StackOverflowError e) { System.out.println("StackOverflowError at depth " + (depth > 1000 ? "over 1000" : "" + depth)); }
        }
        Thread t = new Thread() { public void run() { depth = 0; try { down(); } catch (StackOverflowError e) { System.out.println("thread: StackOverflowError"); } } };
        t.start(); try { t.join(); } catch (InterruptedException e) {}
        System.out.println("done");
    }
}
