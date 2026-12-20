#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A stand-in DMR ID lookup service for the net tests, answering as dv-lists
does: GET /id/<id> gives {"id", "callsign", "name", "country"} for the IDs
below, and 404 for any other. Made-up callsigns only. Each request is logged.
It also serves /proxylist.jsp, a stand-in for EchoLink's public proxy list,
in its layout: a busy proxy, a ready one that is not there (port 9), and
elnode's proxy at PXPORT.
    idstub.py PORT LOG [PXPORT]"""
import json
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

ROW = """
<tr class="normal-row">
<td>%s&nbsp;</td>
<td>%s&nbsp;</td>
<td>%s&nbsp;</td>
<td>22:17&nbsp;</td>
<td><font color="%s">%s&nbsp;</font></td>
<td>1.2.5c&nbsp;</td>
<td>Test bench&nbsp;</td>
</tr>
"""

IDS = {
    2340099: ("XX0ZZZ", "Zed", "Testland"),
}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        with open(sys.argv[2], "a") as log:
            log.write("GET %s\n" % self.path)
        if self.path == "/proxylist.jsp":
            px = sys.argv[3] if len(sys.argv) > 3 else "8100"
            page = ("<html><body><table>" + ROW % ("TEST BUSY", "127.0.0.1", "9", "Red", "Busy")
                    + ROW % ("TEST GONE", "127.0.0.1", "9", "Green", "Ready")
                    + ROW % ("TEST ELNODE", "127.0.0.1", px, "Green", "Ready") + "</table></body></html>").encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html;charset=ISO-8859-1")
            self.send_header("Content-Length", str(len(page)))
            self.end_headers()
            self.wfile.write(page)
            return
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
