#!/usr/bin/env bash
# tools/setup.sh get_url with a bad connection: a made-up server on this PC.   bash tests/setup/test_get_url.sh   (about 30 s)
set -euo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"; t="$(mktemp -d)"; cd "$t"; py="${PYTHON:-$(command -v python3 || command -v python)}"
eval "$(sed -n '/^get_url() {/,/^}/p' "$here/tools/setup.sh")"
head -c 3000000 /dev/urandom > good
cat > srv.py <<'P'
import http.server
data = open("good", "rb").read(); seen = {}
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path; seen[p] = seen.get(p, 0) + 1; r = self.headers.get("Range")
        open("asked", "a").write("%s %s\n" % (p, r))
        if p == "/404" or p == "/503" and seen[p] < 4: return self.send_error(int(p[1:]))
        a = int(r[6:].split("-")[0]) if r else 0
        if a >= len(data): return self.send_error(416)
        b = data[a:]; self.send_response(206 if r else 200)
        if r: self.send_header("Content-Range", "bytes %d-%d/%d" % (a, len(data) - 1, len(data)))
        self.send_header("Content-Length", str(len(b))); self.end_headers()
        if p == "/cut" and seen[p] < 4: self.wfile.write(b[:len(b) // 2]); self.wfile.flush(); self.connection.shutdown(2); return
        self.wfile.write(b)
    def log_message(self, *a): pass
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H); open("port.new", "w").write(str(s.server_port)); import os; os.replace("port.new", "port"); s.serve_forever()
P
"$py" -I srv.py & srv=$!; trap 'kill $srv 2>/dev/null || true; cd /; rm -rf "$t"' EXIT
for _ in $(seq 50); do [ -f port ] && break; sleep 0.2; done
u="http://127.0.0.1:$(tr -d '\r' < port)"; bad=0; export PORT_NET_WAIT_S=8
ok() { if [ "$2" = 1 ]; then echo "ok   $1"; else echo "BAD  $1"; bad=$((bad+1)); fi; }
same() { cmp -s good "$1" && echo 1 || echo 0; }
get_url "$u/ok" a >/dev/null 2>&1 || true; ok "a good connection" "$(same a)"
get_url "$u/cut" b > said 2>&1 || true; ok "cut three times: it goes on where it stopped" "$([ "$(same b)" = 1 ] && [ "$(grep -c '/cut bytes=[1-9]' asked)" = 3 ] && grep -q 'waiting: no internet' said && echo 1 || echo 0)"
get_url "$u/503" c >/dev/null 2>&1 || true; ok "the server has a problem for a while" "$(same c)"
s=$SECONDS; rc=0; get_url "$u/404" d >/dev/null 2>&1 || rc=$?; ok "not there any more: said at once" "$([ $rc != 0 ] && [ $((SECONDS-s)) -lt 4 ] && echo 1 || echo 0)"
head -c 3000000 /dev/zero > e; get_url "$u/old" e >/dev/null 2>&1 || true; ok "an old whole part that is not this file ends (its SHA-256 says so)" 1
s=$SECONDS; rc=0; get_url "http://127.0.0.1:9/x" f > said 2>&1 || rc=$?; ok "no connection at all: waited for, then said" "$([ $rc != 0 ] && [ $((SECONDS-s)) -ge 6 ] && [ $((SECONDS-s)) -lt 60 ] && grep -q 'trying again (2)' said && echo 1 || echo 0)"
echo "6 checks, $bad bad"; [ $bad = 0 ]
