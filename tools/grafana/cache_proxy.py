#!/usr/bin/env python3
# A local read cache between Grafana and the telemnyx query API.
#
# The query API takes 1.5-3 s per request (KV, then the device's actor and the SIM status), and the
# dashboard asks for the same URL from 11 panels on every refresh. This proxy keeps the latest copy
# of each URL Grafana has asked for, refreshes it in the background every REFRESH_S seconds, and
# answers Grafana from memory. Upstream load drops to one request per URL per refresh, and panels
# load instantly with data at most about REFRESH_S + one fetch old (the X-Cache-Age header).
#
#   python3 tools/grafana/cache_proxy.py [--port 3001] [--refresh 5]
#
# Only GET /devices/<id>, /metrics and /healthz are forwarded. GET / serves the HTML dashboard
# (tools/dashboard/index.html), which reads the same cache. Listens on 127.0.0.1 only.
# Standard library only.

import argparse
import json
import os
import re
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

UPSTREAM = "https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com"
ALLOWED_PATH = re.compile(r"^/(devices/[a-z0-9-]{1,32}|metrics|healthz)$")
HTTP_TIMEOUT = 20  # s
IDLE_S = 120  # stop refreshing a URL nobody has asked for in this long
USER_AGENT = "telemnyx-grafana-cache/1"
HERE = os.path.dirname(os.path.abspath(__file__))
DASHBOARD = os.path.join(HERE, "..", "dashboard", "index.html")


class Entry:
    def __init__(self):
        self.lock = threading.Lock()  # one upstream fetch per path at a time
        self.status = None
        self.body = b""
        self.fetched_at = 0.0
        self.last_asked = time.time()


cache = {}
cache_lock = threading.Lock()


def log(**fields):
    print(json.dumps({"t": time.strftime("%H:%M:%S"), **fields}), flush=True)


def fetch(path: str, entry: Entry, only_if_empty: bool = False):
    """
        Fetches path from upstream into entry. A failed fetch keeps the previous copy.
        only_if_empty: skip it if another request filled the entry while this one waited.
    """
    with entry.lock:
        if only_if_empty and entry.status is not None:
            return
        start = time.time()
        request = urllib.request.Request(f"{UPSTREAM}{path}", headers={"User-Agent": USER_AGENT})
        try:
            with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT) as response:
                entry.status, entry.body = response.status, response.read()
        except urllib.error.HTTPError as e:
            entry.status, entry.body = e.code, e.read()
        except OSError as e:
            log(evt="fetch_failed", path=path, error=str(e))
            return
        entry.fetched_at = time.time()
        took_ms = round((entry.fetched_at - start) * 1000)
        log(evt="fetched", path=path, status=entry.status, took_ms=took_ms)


def refresher(refresh_s: float):
    while True:
        time.sleep(refresh_s)
        now = time.time()
        with cache_lock:
            items = list(cache.items())
        for path, entry in items:
            if now - entry.last_asked > IDLE_S:
                with cache_lock:
                    cache.pop(path, None)
            elif not entry.lock.locked():
                threading.Thread(target=fetch, args=(path, entry), daemon=True).start()


class Server(ThreadingHTTPServer):
    # Grafana opens a connection per panel at once; the default backlog of 5 resets the rest.
    request_queue_size = 64
    daemon_threads = True


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path in ("/", "/index.html"):
            self.send_dashboard()
            return
        if not ALLOWED_PATH.match(path):
            self.send_error(404)
            return
        with cache_lock:
            entry = cache.setdefault(path, Entry())
        entry.last_asked = time.time()
        if entry.status is None:
            fetch(path, entry, only_if_empty=True)  # first requests for a path share one fetch
        if entry.status is None:
            self.send_error(502, "upstream unreachable")
            return
        self.send_response(entry.status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(entry.body)))
        self.send_header("X-Cache-Age", f"{time.time() - entry.fetched_at:.1f}")
        self.end_headers()
        self.wfile.write(entry.body)

    def send_dashboard(self):
        with open(DASHBOARD, "rb") as f:  # read each time, so edits show on reload
            body = f.read()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass  # one line per upstream fetch is enough


def main():
    parser = argparse.ArgumentParser(description="Local read cache for the telemnyx query API.")
    parser.add_argument("--port", type=int, default=3001,
                        help="Port on 127.0.0.1. (Default: 3001)")
    parser.add_argument("--refresh", type=float, default=5,
                        help="Seconds between background refreshes. (Default: 5)")
    args = parser.parse_args()

    threading.Thread(target=refresher, args=(args.refresh,), daemon=True).start()
    server = Server(("127.0.0.1", args.port), Handler)
    log(evt="listening", port=args.port, upstream=UPSTREAM, refresh_s=args.refresh)
    server.serve_forever()


if __name__ == "__main__":
    main()
