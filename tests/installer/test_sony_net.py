"""The downloads from Sony with a bad connection (tools/sony_files.py download). A made-up server on this PC, no game file.
    python -I tests/installer/test_sony_net.py            (about 40 s)"""
import http.server, os, socket, sys, tempfile, threading, time
os.environ["PORT_NET_WAIT_S"] = "9"
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import sony_files as s

data = os.urandom(3 << 20)
seen, asked, said = {}, [], []
s.say = said.append


class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path
        seen[p] = seen.get(p, 0) + 1
        r = self.headers.get("Range")
        asked.append(r)
        if p == "/404" or p == "/503" and seen[p] < 3:
            return self.send_error(int(p[1:]))
        at = int(r[6:-1]) if r else 0
        b = (b"x" * len(data) if p == "/bad" else data)[at:]
        self.send_response(206 if at else 200)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        if p == "/cut" and seen[p] < 4:
            self.wfile.write(b[:len(b) // 2])
            self.wfile.flush()
            self.connection.shutdown(2)
            return
        self.wfile.write(b)

    def log_message(self, *a):
        pass


class P:
    def add(self, n, w):
        pass


srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
x = socket.socket(); x.bind(("127.0.0.1", 0)); nobody = x.getsockname()[1]; x.close()
top = tempfile.mkdtemp()
bad = 0


def case(name, path, want, port=0):
    global bad
    asked.clear(); said.clear()
    out = os.path.join(top, path[1:])
    try:
        s.download(f"http://127.0.0.1:{port or srv.server_port}{path}", out, len(data), "the update", P(),
                   lambda q: None if open(q, "rb").read() == data else "wrong checksum")
        r = "good"
    except s.Fail as e:
        r = str(e)
    ok = want(r)
    bad += not ok
    print("ok  " if ok else "BAD ", name, "" if ok else f"-> {r} {asked} {said}", flush=True)


case("a good connection", "/ok", lambda r: r == "good" and asked == [None])
case("cut three times: it goes on where it stopped", "/cut", lambda r: r == "good" and len(asked) == 4 and all(asked[1:]) and any("waiting: no internet" in l for l in said))
case("the server has a problem for a while", "/503", lambda r: r == "good" and any("waiting: Sony has a problem (503)" in l for l in said))
case("not there any more: said at once", "/404", lambda r: "404" in r and len(asked) == 1)
case("damaged twice", "/bad", lambda r: "twice" in r and len(asked) == 2)
case("no connection at all", "/gone", lambda r: "failed" in r and any("waiting: no internet connection, trying again (2)" in l for l in said), nobody)
print(f"6 checks, {bad} bad")
sys.exit(bad > 0)
