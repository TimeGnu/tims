#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test FETCH against nginx and some servers that misbehave.

Run by "make check". Needs root and nginx.
"""
import os
import random
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

from tn3270 import HOST, INTERFACE, Terminal, network_machine

PORT = 8091
failed = 0


def check(what, good, screen=""):
    global failed
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print("\n".join("      " + x for x in screen.splitlines()))


class Odd(socketserver.StreamRequestHandler):
    """Answers that a well-behaved server would not give"""

    def handle(self):
        path = self.rfile.readline().decode().split()[1]
        while self.rfile.readline().strip():
            pass
        if path == "/chunked":
            self.wfile.write(b"HTTP/1.1 200 OK\r\n"
                             b"Transfer-Encoding: chunked\r\n\r\n")
            for i in range(500):
                piece = b"%d\n" % i
                self.wfile.write(b"%x;note=1\r\n%s\r\n" % (len(piece), piece))
            self.wfile.write(b"0\r\n\r\n")
        elif path == "/short":
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n"
                             b"\r\nonly this")
        elif path == "/circle":
            self.wfile.write(b"HTTP/1.1 302 Found\r\nLocation: /circle\r\n"
                             b"\r\n")
        elif path == "/secure":
            self.wfile.write(b"HTTP/1.1 301 Moved\r\n"
                             b"Location: https://example.org/\r\n\r\n")
        elif path == "/nonsense":
            self.wfile.write(os.urandom(20000))
        elif path == "/badchunk":
            self.wfile.write(b"HTTP/1.1 200 OK\r\n"
                             b"Transfer-Encoding: chunked\r\n\r\n"
                             b"ffffffffffffffffffff\r\nabc")
        elif path == "/closing":
            self.wfile.write(b"HTTP/1.0 200 OK\r\n\r\nuntil the end")


def main():
    nginx = shutil.which("nginx") or shutil.which("nginx", path="/usr/sbin")
    if os.geteuid() != 0 or not nginx:
        print("--    FETCH tests skipped: they need root and nginx")
        return
    folder = tempfile.mkdtemp()
    os.chmod(folder, 0o755)
    www = os.path.join(folder, "www")
    os.makedirs(os.path.join(www, "sub"))
    big = random.Random(7).randbytes(10_000_000)
    with open(os.path.join(www, "big.bin"), "wb") as f:
        f.write(big)
    shutil.copy("COPYING", os.path.join(www, "gpl.txt"))
    with open(os.path.join(www, "words"), "w", encoding="utf-8") as f:
        f.write("Grüße aus dem Café, señor\n")
    with open(os.path.join(www, "empty"), "wb"):
        pass
    config = os.path.join(folder, "nginx.conf")
    with open(config, "w", encoding="utf-8") as f:
        f.write(f"""
worker_processes 1; pid {folder}/pid; error_log {folder}/error.log;
events {{ worker_connections 64; }}
http {{
  access_log {folder}/access.log;
  client_body_temp_path {folder}/t1; proxy_temp_path {folder}/t2;
  fastcgi_temp_path {folder}/t3; uwsgi_temp_path {folder}/t4;
  scgi_temp_path {folder}/t5;
  server {{
    listen {HOST}:{PORT}; root {www};
    location /old {{ return 301 http://{HOST}:{PORT}/gpl.txt; }}
  }}
}}
""")
    m = web = None
    try:
        m = network_machine(folder)
        web = subprocess.Popen([nginx, "-c", config, "-g", "daemon off;"])
        server = socketserver.ThreadingTCPServer((HOST, 0), Odd)
        server.daemon_threads = True
        threading.Thread(target=server.serve_forever, daemon=True).start()
        site, odd = (f"http://{HOST}:{PORT}",
                     f"http://{HOST}:{server.server_address[1]}")
        a = Terminal(m)
        a.first_user("alice", "correct horse")

        def fetch(rest):
            a.key("Clear")
            return a.run("fetch " + rest)

        s = fetch(f"{site}/gpl.txt licence text")
        check("a text file", "written to ALICE.LICENCE" in s, s)
        a.wait_state("READY")
        a.key("Clear")
        a.enter(f"fetch {site}/big.bin big")
        s = a.wait("bytes written", 120)
        check("10 MB: " + next((x.split(", ")[1] for x in s.splitlines()
                                if "bytes written" in x), "?"),
              "10000000 bytes written to ALICE.BIG" in s, s)
        s = fetch(f"{site}/empty nothing")
        check("an empty file", "0 bytes written" in s, s)
        fetch(f"{site}/words words text")
        s = a.run("type words")
        check("letters with accents", "Grüße aus dem Café, señor" in s, s)
        s = fetch(f"{site}/old moved text")
        check("a file that has moved", "Moved to" in s and
              "written to ALICE.MOVED" in s, s)
        s = fetch(f"{site}/missing none")
        check("a missing file", "404" in s and "READY (8)" in s, s)
        s = fetch(f"{odd}/chunked chunks text")
        check("a file in pieces", "bytes written" in s, s)
        s = fetch(f"{odd}/closing closing text")
        check("a file of unknown length", "13 bytes written" in s, s)
        s = fetch(f"{odd}/short short")
        check("a file that breaks off", "after 9 bytes" in s, s)
        s = fetch(f"{odd}/circle none")
        check("a server that sends us in circles", "circles" in s, s)
        s = fetch(f"{odd}/secure none")
        check("a server that sends us to an encrypted one",
              "Moved to https://example.org/" in s and "READY (8)" in s, s)
        s = fetch(f"{odd}/nonsense none")
        check("nonsense", "makes no sense" in s, s)
        s = fetch(f"{odd}/badchunk none")
        check("an absurd length", "READY (8)" in s, s)
        s = fetch(f"{site}/gpl.txt bob.data")
        a.key("Clear")
        s = a.run("list")
        check("nothing incomplete is kept", "SHORT" not in s and
              "NONE" not in s, s)

        # Did it all survive the network, the disk and a shutdown?
        a.enter("shutdown")
        m.wait_log("TIMS has shut down")
        m.stop()

        def stored(name):
            return subprocess.run(
                [sys.executable, "tools/mkdisk.py", "get", m.disk, name],
                capture_output=True, check=True).stdout

        with open("COPYING", "rb") as f:
            licence = f.read()
        check("every byte of the 10 MB is right",
              stored("ALICE.BIG") == big)
        check("and every line of the text",
              stored("ALICE.LICENCE") == licence and
              stored("ALICE.MOVED") == licence)
        check("and the pieces fit together", stored("ALICE.CHUNKS") ==
              b"".join(b"%d\n" % i for i in range(500)))
    except (TimeoutError, RuntimeError) as error:
        check(str(error).split("\n", maxsplit=1)[0], False, str(error))
    finally:
        if web:
            web.terminate()
        if m:
            m.remove()
        subprocess.run(["ip", "link", "del", INTERFACE], check=False,
                       stderr=subprocess.DEVNULL)
        shutil.rmtree(folder, ignore_errors=True)
    sys.exit(failed)


if __name__ == "__main__":
    main()
