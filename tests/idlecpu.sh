#!/bin/bash
# idlecpu.sh APP...: start each app, let it settle 30 s, then its CPU time over the next 20 s (idle cost); stop it by PID
ppcpids() { pgrep -U "$(id -u)" -lf -- "^/Library/Behistun/ppcx |Caches/ppcx/apps/" |
  awk '/LaunchCFMApp/ || !/ppcx \/Library\/Behistun\/(System|versioncue)\/|Version Cue/ {print $1}' | sort -n; }
cpusec() { ps -o time= -p "$1" 2>/dev/null | awk -F'[:.]' '{ if (NF==3) print $1*60+$2+$3/100; else print $1*3600+$2*60+$3+$4/100 }'; }
for app in "$@"; do
  before=" $(ppcpids | tr '\n' ' ') "
  (cd /tmp && nohup /Library/Behistun/behistun "$app" >/dev/null 2>&1 &)
  sleep 30
  new=""; for p in $(ppcpids); do case "$before" in *" $p "*) ;; *) new="$new $p";; esac; done
  out=""
  for p in $new; do a=$(cpusec $p); out="$out $p:$a"; done
  sleep 20
  res=""
  for pa in $out; do p=${pa%%:*}; a=${pa#*:}; b=$(cpusec $p); res="$res $(echo "$a $b" | awk '{printf "%.1f%%", ($2-$1)/20*100}')"; done
  printf "%-28s idle CPU:%s\n" "$(basename "$app" .app)" "$res"
  kill $new 2>/dev/null; sleep 3; for p in $new; do kill -0 $p 2>/dev/null && kill -9 $p; done
  sleep 2
done
