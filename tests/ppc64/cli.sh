#!/bin/bash
# cli.sh [ROOT]: command line behaviour of behistun with both Mac OS X subsystems installed in ROOT (/Library/Behistun).
# Needs arch.c built with Xcode 3 in the folder it runs in: gcc -arch ppc (arch.ppc), -arch ppc64 (arch.ppc64), and
# both in one file (arch.fat), each with -framework CoreServices.
R="${1:-/Library/Behistun}"; B="$R/behistun"; D=$PWD; export OAH_NO_SETTINGS=1; ok=0; bad=0
t() { local want="$1" n="$2" got; shift 2; got=$("$@" 2>&1 </dev/null); if printf '%s' "$got" | grep -qE -- "$want"; then ok=$((ok+1)); else bad=$((bad+1)); echo "BAD $n: want /$want/ got: $(printf '%s' "$got" | head -c 400)"; fi; }
s() { t "$1" "$2" bash -c "$3"; }
export B R D PATH=$PATH:$PWD/links; mkdir -p links "sp ace"; ln -sf $B links/behistun; ln -sfn ../rel links/bh2; ln -sfn "$B" rel; cp -f arch.fat "sp ace/my tool"; cp -f arch.fat links/fattool; cp -f arch.ppc links/tool32
# which code and system
t "^64-bit sys 105" fat $B ./arch.fat
t "^32-bit sys 106" fat-SL env OAH_USE_LEOPARD=0 $B ./arch.fat
t "^64-bit sys 105" fat-L env OAH_USE_LEOPARD=1 $B ./arch.fat
t "^32-bit sys 106" thin32 $B ./arch.ppc
t "^32-bit sys 105" thin32-L env OAH_USE_LEOPARD=1 $B ./arch.ppc
t "^64-bit sys 105" thin64 $B ./arch.ppc64
t "^64-bit sys 105" thin64-SL env OAH_USE_LEOPARD=0 $B ./arch.ppc64
# finding the program
t "^64-bit.*fattool" "through a link" links/behistun links/fattool
t "^64-bit" "relative link" links/bh2 links/fattool
t "^64-bit.*links/fattool" "name in PATH" links/behistun fattool
t "^32-bit.*links/tool32" "name in PATH, 32" $B tool32
t "^64-bit.*my tool" "space in path" $B "sp ace/my tool"
t "cannot open|no such" "missing" $B nosuchtool
# arguments, streams, status
t "\[a b\] \[\] \[\*\] \[-x\] \[--long=\"q\"\] \[é\]" args $B ./arch.fat "a b" "" "*" -x '--long="q"' é
s "^64.*E=va l" env 'E="va l" $B ./arch.fat'
s "cwd=/private/tmp\$|cwd=/private/tmp" cwd 'cd /tmp; $B $D/arch.fat'
for a in fat ppc ppc64; do export A=$a
 s "^hello" "stdin $a" 'echo hello | $B ./arch.$A cat | tail -1'
 s "^9437184\$" "9 MB through a pipe $a" 'head -c 9437184 /dev/zero | $B ./arch.$A cat | tail -c 9437184 | wc -c | tr -d " "'
 s "^rc 42" "status $a" '$B ./arch.$A exit 42 >/dev/null; echo rc $?'
 s "^rc 143" "signal 15 $a" '$B ./arch.$A kill 15 >/dev/null 2>&1; echo rc $?'
 s "^rc 137" "signal 9 $a" '$B ./arch.$A kill 9 >/dev/null 2>&1; echo rc $?'
 s "^to stderr\$" "stderr apart $a" '$B ./arch.$A err 2>&1 >/dev/null | grep -v "^\[behistun"'
 s "^y y rc 141" "closed pipe $a" 'set -o pipefail; $B ./arch.$A yes | sed 1d | head -2 | tr "\n" " "; echo rc ${PIPESTATUS[0]}'
 s "tty=111.*" "terminal $a" 'script -q /dev/null $B ./arch.$A'
 s "^32-bit sys 10[56]" "starts 32 $a" '$B ./arch.$A run "./arch.ppc x" | tail -1'
 s "^64-bit sys 105" "starts 64 $a" '$B ./arch.$A run "./arch.ppc64 x" | tail -1'
 s "^(64|32)-bit" "starts fat $a" '$B ./arch.$A run "./arch.fat x" | tail -1'
done
s "^64-bit" "64, 32, 64 through shells" '$B ./arch.ppc64 run "./arch.ppc run \"./arch.ppc64 z\"" | tail -1'
s "^32-bit" "32, 64, 32, 32 through shells" '$B ./arch.ppc run "./arch.ppc64 run \"./arch.ppc run \\\"./arch.ppc z\\\"\"" | tail -1'
s "^64-bit" "64, 32 app, fat in a shell script" 'printf "#!/bin/sh\n./arch.ppc run ./arch.ppc64\n" > s2.sh; chmod +x s2.sh; $B ./arch.ppc64 run ./s2.sh | tail -1'
t "^64-bit.*\[s1\]" "script" bash -c 'printf "#!/bin/sh\n./arch.fat s1\n" > scr.sh; chmod +x scr.sh; $B ./scr.sh'
s "^64-bit.*\[-j\]" "in xargs" 'echo -j | xargs $B ./arch.fat'
echo "$ok ok, $bad bad"
