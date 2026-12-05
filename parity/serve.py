#!/usr/bin/env python3
"""Serve collect.html on 127.0.0.1:PORT, echo request headers (in arrival order), save results.

Results go to parity/results/<label>.json, with the headers of the page request and of a
fetch() request attached, as the browser sent them.
"""
import json
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "results")
PAGE_HEADERS = {}
TINY_PDF = (b"%PDF-1.1\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
            b"2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
            b"3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]>>endobj\n"
            b"trailer<</Root 1 0 R>>\n%%EOF\n")


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, code, body, ctype="application/json"):
        b = body.encode() if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.send_header("Cache-Control", "no-store")
        # Ask for all client hints, as many real sites do.
        self.send_header("Accept-CH", "Sec-CH-UA-Full-Version-List, Sec-CH-UA-Platform-Version, "
                         "Sec-CH-UA-Arch, Sec-CH-UA-Bitness, Sec-CH-UA-Model, Sec-CH-UA-WoW64, "
                         "Sec-CH-UA-Form-Factors")
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        u = urlparse(self.path)
        hdrs = [[k, v] for k, v in self.headers.items()]
        if u.path == "/collect.html":
            label = parse_qs(u.query).get("label", ["unknown"])[0]
            PAGE_HEADERS[label] = hdrs
            self.send(200, open(os.path.join(HERE, "collect.html"), "rb").read(), "text/html")
        elif u.path == "/tiny.pdf":
            self.send(200, TINY_PDF, "application/pdf")
        elif u.path == "/headers":
            self.send(200, json.dumps(hdrs))
        else:
            self.send(404, "{}")

    def do_POST(self):
        u = urlparse(self.path)
        if u.path != "/result":
            self.send(404, "{}")
            return
        label = parse_qs(u.query).get("label", ["unknown"])[0]
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        data["headers.page"] = PAGE_HEADERS.get(label)
        os.makedirs(OUT, exist_ok=True)
        with open(os.path.join(OUT, label + ".json"), "w") as f:
            json.dump(data, f, indent=1, sort_keys=True)
        self.send(200, "{}")


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8737
    ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
