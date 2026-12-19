#!/bin/bash
# tls_https.sh: https from PowerPC code (10.6's CFNetwork, NSURLConnection) through ppcx's SecureTransport bridge
# (translator/src/tls.c). Needs the network. Valid sites must load; bad certificates must be refused (-1202).
# BEHISTUN=path/to/ppcx (default /Library/Behistun/ppcx), PPCX_ROOT (default /Library/Behistun).
R=${PPCX_ROOT:-/Library/Behistun}; X=${BEHISTUN:-$R/ppcx}; P=$R/System/Library/Frameworks/Python.framework/Versions/2.6
T=$(mktemp -d /tmp/tlstest.XXXXXX); trap 'rm -rf "$T"' EXIT
cat > "$T/https.py" <<'EOF'
from Foundation import *
import sys
for u in sys.argv[1:]:
    req = NSURLRequest.requestWithURL_cachePolicy_timeoutInterval_(NSURL.URLWithString_(u), 1, 20)
    d, resp, err = NSURLConnection.sendSynchronousRequest_returningResponse_error_(req, None, None)
    st = resp.statusCode() if (resp is not None and hasattr(resp, 'statusCode')) else 0
    print '%s %s %s' % (u, st, err.code() if err is not None else 0)
EOF
out=$(cd "$T" && PPCX_ROOT=$R OAH_GTB=1 PYTHONHOME=$P PPCX_PREBRIDGE_DYLD=1 PYTHONPATH=$R/native/py26compat "$X" $P/bin/python2.6 "$T/https.py" \
  https://example.com/ https://www.apple.com/ https://expired.badssl.com/ https://wrong.host.badssl.com/ https://self-signed.badssl.com/ 2>/dev/null)
pass=0; fail=0
check() { if echo "$out" | grep -q "^$1 $2 $3\$"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1 (want status $2 error $3): $(echo "$out" | grep "^$1 ")"; fail=$((fail+1)); fi; }
check https://example.com/ 200 0
check https://www.apple.com/ 200 0
check https://expired.badssl.com/ 0 -1202
check https://wrong.host.badssl.com/ 0 -1202
check https://self-signed.badssl.com/ 0 -1202
echo "$pass passed, $fail failed"; [ $fail = 0 ]
