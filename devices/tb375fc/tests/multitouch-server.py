#!/usr/bin/env python3
import http.server, json, pathlib, sys, time
page = pathlib.Path(sys.argv[1])
log = pathlib.Path(sys.argv[2])
class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        data = page.read_bytes()
        self.send_response(200); self.send_header('Content-Type', 'text/html; charset=utf-8'); self.send_header('Cache-Control', 'no-store'); self.send_header('Content-Length', str(len(data))); self.end_headers(); self.wfile.write(data)
    def do_POST(self):
        n = int(self.headers.get('Content-Length', 0))
        if n > 4096: self.send_error(413); return
        state = json.loads(self.rfile.read(n)); state['host_time'] = time.time()
        with log.open('a') as out: out.write(json.dumps(state) + '\n')
        print(json.dumps(state), flush=True)
        self.send_response(204); self.end_headers()
server = http.server.ThreadingHTTPServer(('192.168.20.1', 8765), Handler)
server.timeout = 1
end = time.monotonic() + 900
while time.monotonic() < end: server.handle_request()
server.server_close()
