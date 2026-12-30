/* osaq2: more AppleScript in the process - StandardAdditions file I/O (open for access, write, read, get eof,
   close), info for / list folder / POSIX file and path conversions, path to standard folders (as booleans),
   script objects, handlers and recursion, run script, store script / load script, try / on error, considering
   case, date arithmetic in a fixed date, number formatting, records and lists coerced, the clipboard-free
   text utilities. Files under /tmp/osaq2.d, removed at the end. gcc -arch ppc -o osaq2 osaq2.c -framework Carbon */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

static void run(ComponentInstance as, const char *label, const char *src) {
    AEDesc s, r;
    OSAID id = kOSANullScript, res = kOSANullScript;
    OSAError e;
    char buf[512] = "";
    AECreateDesc(typeChar, src, strlen(src), &s);
    e = OSACompile(as, &s, kOSAModeNull, &id);
    if (!e) e = OSAExecute(as, id, kOSANullScript, kOSAModeNull, &res);
    if (!e && res != kOSANullScript && !OSADisplay(as, res, typeChar, kOSAModeNull, &r)) {
        Size n = AEGetDescDataSize(&r);
        if (n > 500) n = 500;
        AEGetDescData(&r, buf, n);
        buf[n] = 0;
        AEDisposeDesc(&r);
    }
    printf("%-26s -> %d %s\n", label, (int)e, buf);
    if (id != kOSANullScript) OSADispose(as, id);
    if (res != kOSANullScript) OSADispose(as, res);
    AEDisposeDesc(&s);
}

int main(void) {
    ComponentInstance as = OpenDefaultComponent(kOSAComponentType, kAppleScriptSubtype);
    printf("AppleScript component %s\n", as ? "open" : "missing");
    if (!as) return 1;
    system(
        "rm -rf /tmp/osaq2.d; mkdir -p /tmp/osaq2.d/sub; echo one > /tmp/osaq2.d/a.txt; echo two > /tmp/osaq2.d/b.txt");
    run(as, "write and read",
        "set f to POSIX file \"/tmp/osaq2.d/w.txt\"\n"
        "set r to open for access f with write permission\n"
        "set eof r to 0\n"
        "write \"line one\" & return & \"line two\" to r\n"
        "close access r\n"
        "set t to read f\n"
        "return {count of paragraphs of t, paragraph 2 of t, get eof f}");
    run(as, "read with delimiter", "return read (POSIX file \"/tmp/osaq2.d/w.txt\") using delimiter return");
    run(as, "read binary as data",
        "set r to open for access POSIX file \"/tmp/osaq2.d/w.txt\"\nset n to read r for 4\nclose access r\nreturn n");
    run(as, "write list as list",
        "set f to POSIX file \"/tmp/osaq2.d/l.dat\"\nset r to open for access f with write permission\nwrite {1, \"two\", 3.5} to r as list\nclose access r\n"
        "return read f as list");
    run(as, "file not found", "try\nread POSIX file \"/tmp/osaq2.d/none.txt\"\non error m number n\nreturn n\nend try");
    run(as, "list folder", "return list folder POSIX file \"/tmp/osaq2.d\" without invisibles");
    run(as, "info for",
        "set i to info for POSIX file \"/tmp/osaq2.d/a.txt\"\nreturn {size of i, folder of i, name of i, name extension of i}");
    run(as, "info for folder", "return folder of (info for POSIX file \"/tmp/osaq2.d/sub\")");
    run(as, "POSIX path round trip", "return POSIX path of (POSIX file \"/tmp/osaq2.d/a.txt\" as alias)");
    run(as, "HFS path ends",
        "set p to (POSIX file \"/tmp/osaq2.d/a.txt\") as string\nreturn p ends with \":osaq2.d:a.txt\"");
    run(as, "path to folders",
        "set l to {}\nrepeat with k in {desktop, documents folder, preferences, application support, fonts, home folder}\n"
        "set end of l to ((path to k) as string) ends with \":\"\nend repeat\nreturn l");
    run(as, "path to system",
        "return {(path to system folder) as string ends with \"System:\", (path to library folder from system domain) as string ends with \"Library:\"}");
    run(as, "store and load script",
        "script S\nproperty n : 41\non bump()\nset n to n + 1\nreturn n\nend bump\nend script\n"
        "store script S in POSIX file \"/tmp/osaq2.d/s.scpt\" replacing yes\n"
        "set L to load script POSIX file \"/tmp/osaq2.d/s.scpt\"\nreturn {L's bump(), L's bump()}");
    run(as, "run script text", "return run script \"return 6 * 7\"");
    run(as, "handlers and recursion",
        "on fact(n)\nif n < 2 then return 1\nreturn n * fact(n - 1)\nend fact\nreturn fact(12)");
    run(as, "script object inheritance",
        "script A\non hi()\nreturn \"A\"\nend hi\nend script\nscript B\nproperty parent : A\non hi()\nreturn \"B\" & continue hi()\nend hi\nend script\nreturn B's hi()");
    run(as, "considering case",
        "considering case\nset a to (\"abc\" = \"ABC\")\nend considering\nreturn {a, \"abc\" = \"ABC\"}");
    run(as, "date arithmetic",
        "set d to date \"Monday, January 1, 2001 12:00:00 PM\"\nset d2 to d + 40 * days + 3 * hours\n"
        "return {year of d2, month of d2 as integer, day of d2, hours of d2, weekday of d2 as string, (d2 - d) div hours}");
    run(as, "numbers",
        "return {round 2.5, round 3.5, round -2.5 rounding toward zero, 7 / 2, 1.0E+20 as string, 0.1 + 0.2 = 0.3}");
    run(as, "coercions",
        "return {\"42\" as integer, 3 as string, {1, 2} as string, {a:1} as list, \"3.25\" as real, true as integer}");
    run(as, "lists",
        "set l to {5, 3, 9, 1}\nset end of l to 7\nset beginning of l to 0\nreturn {count of l, item 3 of l, items 2 thru 4 of l, rest of l, reverse of l}");
    run(as, "records", "set r to {a:1, b:\"x\"} & {c:3, a:9}\nreturn {a of r, c of r, count of r}");
    run(as, "text",
        "return {characters 2 thru 4 of \"abcdef\" as string, words of \"the quick brown\", (count words of \"a b  c\"), \"abc\" contains \"bc\", \"x\" is in {\"x\", \"y\"}}");
    run(as, "unicode text",
        "set t to \"caf\" & (character id 233)\nreturn {count of t, id of character 4 of t, id of (character id 8364)}");
    run(as, "error numbers", "try\n1 / 0\non error m number n\nreturn n\nend try");
    run(as, "random in range", "set x to random number from 1 to 6\nreturn x >= 1 and x <= 6");
    run(as, "system attribute", "return (system attribute \"sysv\") > 4096");
    run(as, "do shell script quoting", "return do shell script \"printf %s \" & quoted form of \"it's a test\"");
    run(as, "time to GMT", "return (time to GMT) mod 900");
    system("rm -rf /tmp/osaq2.d");
    printf("done\n");
    return 0;
}
