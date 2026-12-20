#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A stand-in DMR ID lookup service for the net tests, answering as dv-lists
does: GET /id/<id> gives {"id", "callsign", "name", "country"} for the IDs
below, and 404 for any other. Made-up callsigns only. Each request is logged.
    idstub.py PORT LOG"""
import json
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

IDS = {
    2340099: ("XX0ZZZ", "Zed", "Testland"),
}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        with open(sys.argv[2], "a") as log:
            log.write("GET %s\n" % self.path)
        parts = self.path.split("/")
        body, status = {"error": "not found"}, 404
        if len(parts) == 3 and parts[1] == "id" and parts[2].isdigit():
            i = int(parts[2])
            if i in IDS:
                c, n, k = IDS[i]
                body, status = {"id": i, "callsign": c, "name": n, "country": k}, 200
            else:
                body = {"error": "unknown id", "id": i}
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


HTTPServer(("127.0.0.1", int(sys.argv[1])), Handler).serve_forever()
