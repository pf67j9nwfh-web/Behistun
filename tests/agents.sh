#!/bin/bash
# Which background agents install.sh installs, loads and leaves alone (macOS notifies about each one it sees as new).
# The installer's agent step runs on a scratch folder with a stand-in launchctl. usage: tests/agents.sh
set -u; REPO=$(cd "$(dirname "$0")/.." && pwd); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; mkdir -p $W/bin $W/root $W/home/Library/LaunchAgents $W/loaded; F=0
cat > $W/bin/launchctl <<X
#!/bin/bash
echo "\$*" >> $W/log
case "\$1" in
 print) [ -e "$W/loaded/\${2##*/}" ] || exit 113; echo "	pid = 1";;
 load) touch "$W/loaded/\$(basename "\$2" .plist)";;
 unload) rm -f "$W/loaded/\$(basename "\$2" .plist)";;
esac
X
chmod +x $W/bin/launchctl
{ echo 'set -e; say() { :; }; die() { exit 1; }'; awk '/^restart_agent\(\)/{p=1} /^if \[ \$AGENTS = 1 \]/{p=1} /^# The translated spell server/{p=0} p' $REPO/install.sh; } > $W/step.sh
run() { : > $W/log; PATH=$W/bin:$PATH HOME=$W/home REPO=$REPO ROOT=$W/root AGENTDIR=$W/home/Library/LaunchAgents AGENTS=1 SYSTEM=0 BASE=0 bash $W/step.sh; }
have() { for t in $REPO/agents/com.behistun.$1.*.plist; do sed -n "s#.*<string>__ROOT__/\([^<]*\)</string>.*#\1#p" $t | grep -vE '^(behistun|native/Behistun|ppcx|Leopard/ppcx|Classic|Leopard)$' | while read p; do mkdir -p "$W/root/$(dirname "$p")"; touch "$W/root/$p"; done; done; touch $W/root/{ppcx,behistun}; [ $1 != leopard ] || touch $W/root/Leopard/ppcx; }
n() { ls $W/home/Library/LaunchAgents | grep -c "com.behistun.$1"; }
ck() { if [ "$2" = "$3" ]; then echo "ok   $1 ($2)"; else echo "FAIL $1: $2, not $3"; F=1; fi; }
touch $W/root/{ppcx,behistun}; run; ck "no subsystem: Classic's agents, for Classic Setup later" "$(n .) $(n classic)" "3 3"
have classic; run; ck "Classic only" "$(n .)" 3; ck "Classic set up: nothing loaded again" "$(grep -cE '^(un)?load' $W/log)" 0
s0=$(stat -f %i:%m $W/home/Library/LaunchAgents/*); have ppc; run; ck "with 32-bit" "$(n .)" 12; ck "loaded now" "$(grep -c ^load $W/log)" 9
ck "Classic's files kept" "$(stat -f %i:%m $W/home/Library/LaunchAgents/com.behistun.classic*)" "$s0"
have leopard; run; ck "all three" "$(n .)" 19
s0=$(stat -f %i:%m $W/home/Library/LaunchAgents/*); run; ck "update: loaded or unloaded" "$(grep -cE '^(un)?load' $W/log)" 0
ck "update: files kept" "$(stat -f %i:%m $W/home/Library/LaunchAgents/*)" "$s0"; ck "update: restarted" "$(grep -c '^kickstart -k' $W/log)" 19
rm $W/loaded/com.behistun.ppc.fontd; run; ck "one not loaded: loaded again" "$(grep ^load $W/log | sed 's/.*com/com/')" com.behistun.ppc.fontd.plist
echo x >> $W/home/Library/LaunchAgents/com.behistun.ppc.pboard.plist; run; ck "changed file replaced" "$(grep ^load $W/log | sed 's/.*com/com/')" com.behistun.ppc.pboard.plist
rm -rf $W/root/Leopard; run; ck "Leopard removed" "$(n leopard)" 0
ck "agents not started by native/Behistun" "$(for t in $REPO/agents/*.plist; do [ "$(plutil -extract ProgramArguments.0 raw $t)" = __ROOT__/native/Behistun ] || echo $t; done | grep -c .)" 0
ck "bin/Behistun is the released one" "$(shasum $REPO/bin/Behistun | cut -c1-40)" 6266dabdee57e0ed4cc836387c2cc32aa0570d70
# 64-bit first, without Classic; then 32-bit
rm -rf $W/root/* $W/home/Library/LaunchAgents/* $W/loaded/*; have leopard; run; ck "64-bit alone" "$(n .) $(n leopard) $(n classic)" "10 7 3"
have ppc; run; ck "then 32-bit" "$(n .)" 19; ck "loaded now" "$(grep -c ^load $W/log)" 9
exit $F
