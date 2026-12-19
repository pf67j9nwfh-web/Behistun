#!/bin/bash
# launchsweep.sh APP...: start each PowerPC app with the behistun command, wait, and report whether it is still
# running, how many windows its processes have (this Mac's window list, layers below 25), and any load failure or
# fatal fault in its output; then stop every translated process that appeared meanwhile, by PID (helpers such as
# Office's Database Daemon and launcher stubs' real apps - Vue 5's .Vue5.app - included). Run it in the console
# user's session (the window list is that session's). Output: one line per app; logs in /tmp/lsweep/.
# LSWEEP_WAIT: seconds per app (30). Needs ~/Library/Caches/Behistun/hostui (tests/hostq.py builds it).
mkdir -p /tmp/lsweep
W=${LSWEEP_WAIT:-30}
# (not Behistun's own agents and services - fontd, coreservicesd, AppleSpell, Version Cue - which launchd may start
#  meanwhile and which other programs share)
ppcpids() { pgrep -U "$(id -u)" -lf -- "^/Library/Behistun/ppcx |Caches/ppcx/apps/" |
  awk '/LaunchCFMApp/ || !/ppcx \/Library\/Behistun\/(System|versioncue)\/|Version Cue/ {print $1}' | sort -n; }
wins() { echo "windows on" | ~/Library/Caches/Behistun/hostui serve 2>/dev/null | head -1 | /usr/bin/python3 -c "import sys, json
pids = set(int(p) for p in sys.argv[1:]); ws = json.loads(sys.stdin.readline() or '[]')
print(sum(1 for w in ws if w.get('kCGWindowOwnerPID') in pids and w.get('kCGWindowLayer', 0) < 25), sum(1 for w in ws if w.get('kCGWindowOwnerPID') in pids))" "$@"; }
for app in "$@"; do
  name=$(basename "$app" .app); log="/tmp/lsweep/$name.log"
  before=" $(ppcpids | tr '\n' ' ') "
  (cd /tmp && nohup /Library/Behistun/behistun "$app" > "$log" 2>&1 &)
  sleep "$W"
  new=""; for p in $(ppcpids); do case "$before" in *" $p "*) ;; *) new="$new $p";; esac; done
  bad=$(grep -E "Library not loaded|Symbol not found|ppcx: guest SIG|ppcx: host SIG|fatal|guest signal|not implemented" "$log" | head -2 | cut -c1-110 | tr '\n' '|')
  if [ -n "$new" ]; then
    read -r nw na < <(wins $new)
    st="running windows=$nw (all layers $na) procs=$(echo $new | wc -w | tr -d ' ')"
    kill $new 2>/dev/null; sleep 3
    for p in $new; do kill -0 "$p" 2>/dev/null && kill -9 "$p" 2>/dev/null; done
  else st="NOT RUNNING"; fi
  printf "%-28s %-44s %s\n" "$name" "$st" "$bad"
  sleep 3
done
