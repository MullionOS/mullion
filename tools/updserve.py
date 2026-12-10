"""updserve.py - the release server tools/updtest.sh boots against.

    python3 tools/updserve.py DIR PORT [CUT]

A static HTTP server over DIR that honours a Range request - "bytes=N-",
the one form the updater sends - with a 206 and the rest of the file. With
CUT, the first whole-file answer for any file longer than CUT bytes stops
after CUT bytes and drops the connection, once per file: what a Wi-Fi link
did to a ten-megabyte download five times running, and what the updater
now resumes from rather than starting again.
"""
import os
import sys
from http.server import ThreadingHTTPServer, SimpleHTTPRequestHandler

ROOT, PORT = sys.argv[1], int(sys.argv[2])
CUT = int(sys.argv[3]) if len(sys.argv) > 3 else 0
cut_done = set()


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=ROOT, **k)

    def log_message(self, *a):
        pass

    def do_GET(self):
        path = self.translate_path(self.path)
        if not os.path.isfile(path):
            return super().do_GET()
        data = open(path, 'rb').read()
        rng = self.headers.get('Range', '')
        if rng.startswith('bytes=') and rng.endswith('-') and rng[6:-1].isdigit():
            start = int(rng[6:-1])
            if start >= len(data):
                self.send_response(416)
                self.end_headers()
                return
            self.send_response(206)
            self.send_header('Content-Length', str(len(data) - start))
            self.send_header('Content-Range',
                             'bytes %d-%d/%d' % (start, len(data) - 1, len(data)))
            self.end_headers()
            self.wfile.write(data[start:])
            return
        self.send_response(200)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        key = (path, os.stat(path).st_mtime_ns)     # once per serve()
        if CUT and len(data) > CUT and key not in cut_done:
            cut_done.add(key)
            self.wfile.write(data[:CUT])
            self.wfile.flush()
            self.close_connection = True
            return
        self.wfile.write(data)


ThreadingHTTPServer(('127.0.0.1', PORT), Handler).serve_forever()
