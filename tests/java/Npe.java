// Npe.java - NullPointerException (null field call, null array store) and ArithmeticException (division by
// zero) must be thrown and caught: "caught 5 of 5". See tests/java/javatest.sh.
public class Npe {
    static String s;
    public static void main(String[] a) {
        int caught = 0;
        for (int i = 0; i < 3; i++) {
            try { System.out.println(s.length()); } catch (NullPointerException e) { caught++; }
        }
        try { int[] x = null; x[1] = 2; } catch (NullPointerException e) { caught++; }
        try { int z = 0; System.out.println(5 / z); } catch (ArithmeticException e) { caught++; }
        System.out.println("caught " + caught + " of 5");
    }
}
