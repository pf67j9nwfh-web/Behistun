# 64-bit PowerPC tests

`tests/ppc` built as 64-bit programs, and `isa64`, every 64-bit integer instruction on edge values.

1. On a Snow Leopard Mac with Xcode 3 and its 10.5 SDK: `tests/ppc64/build.sh /tmp/t64`
2. Copy `/tmp/t64` to the Mac with Behistun: `tests/ppc64/run.sh /tmp/t64`

Not every difference from Snow Leopard's output is a fault. The expected output came from 32-bit programs on 10.6;
these are 64-bit ones on 10.5. What differs besides is a test's own 32-bit assumption (pointer sizes, `long` variables
for 32-bit results, as in `gdaq`), a time or an address it prints, or something 10.5 does its own way.
`cli.sh [ROOT]` checks command line use (which code and subsystem runs, arguments, pipes, exit status, scripts) with `arch.c`; its first lines say how to build that.
A run on 28 December 2026: `isa64` the same in both; compare new runs with the last one, test by test.
`highq` (system calls, Mach and Core Foundation with data and sizes past 4 GB) and `gcq` (3 GB of garbage collected objects) print
"all ok"; `run.sh` runs them also with `PPCX_HIGHTEST=1`, which puts nearly all of a program's data above 4 GB, so that any address
the translator cuts to 32 bits faults. Run other programs that way too after a change that handles addresses. `memq` shows how much memory a program gets.
`gcthr SECONDS [raw]` and `gcreg` run threads against the garbage collector; `run.sh` runs each eight times, because a fault there comes up only now and then.
`xcode.sh [ROOT]` checks Xcode 3 in the 64-bit subsystem: compilers, garbage collection, gdb, saving, scripts.
`64faults` (which signal a wrong memory access gives) prints what a Power Mac G5 with 10.5.8 printed, `faults.g5.txt`, except two lines: Behistun has memory at 0x7000, and leaves a program's code writable.
All of these programs also ran on that G5 on 29 December 2026: of 195, 114 print the same there. The rest differ in the machine and its settings, in undefined result bits (`mulhw.`, `divw.` in `isa64`), or where Behistun follows Rosetta rather than the G5: floating-point status bits, vector estimates, and tiny vector numbers, which Leopard on a G5 rounds to 0.
That comparison found three faults, fixed since: the signals above, `sysvq` (a semaphore's value passed in a union) and `gdaq` (a count of 0). Known limit: a volume mounted inside `/tmp` and named by a `/tmp/...` path is
taken for the startup disk (`fatq`); by `/private/tmp/...` or in `/Volumes` it is right.
