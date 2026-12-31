#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test TCP/IP over a CTCI link to this machine. Run by "make check".

Needs root, for the network interface, and dnsmasq for a name server.
"""
import os
import random
import shutil
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

from tn3270 import INTERFACE, Machine, Terminal

TIMS, HOST = "192.168.200.2", "192.168.200.1"
failed = 0


def check(what, good, screen=""):
    global failed
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print("\n".join("      " + x for x in screen.splitlines()))


class Echo(socketserver.BaseRequestHandler):
    ended = threading.Event()

    def handle(self):
        try:
            while True:
                data = self.request.recv(65536)
                if not data:
                    break
                self.request.sendall(data)
        except OSError:
            pass
        Echo.ended.set()


class Chat(socketserver.StreamRequestHandler):
    def handle(self):
        self.wfile.write(b"Welcome to the test server\r\n")
        for line in self.rfile:
            text = line.decode().rstrip()
            if text == "bye":
                self.wfile.write(b"Goodbye\r\n")
                return
            self.wfile.write(f"You said: {text}\r\n".encode())


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def serve(handler):
    server = Server((HOST, 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_address[1]


def garbage(count):
    """Send damaged IP packets to TIMS."""
    with socket.socket(socket.AF_INET, socket.SOCK_RAW,
                       socket.IPPROTO_RAW) as s:
        rng = random.Random(1)
        for i in range(count):
            data = bytearray(rng.randbytes(rng.randrange(20, 1400)))
            data[0] = rng.choice((0x45, 0x45, 0x46, 0x4F, 0x41, 0x65))
            data[6:8] = rng.choice((b"\0\0", b"\x20\0", b"\0\x40",
                                    rng.randbytes(2)))
            data[9] = rng.choice((1, 6, 17, rng.randrange(256)))
            data[16:20] = socket.inet_aton(TIMS)
            if i % 3 == 0:      # a right checksum gets it further in
                data[0] = 0x45
                data[10:12] = b"\0\0"
            try:
                s.sendto(bytes(data), (TIMS, 0))
            except OSError:
                pass


def main():
    if os.geteuid() != 0 or not shutil.which("dnsmasq"):
        print("--    network tests skipped: they need root and dnsmasq")
        return
    folder = tempfile.mkdtemp()
    disk = os.path.join(folder, "disk.fba")
    config = os.path.join(folder, "network.txt")
    shutil.copy("build/tims.fba", disk)
    with open(config, "w", encoding="utf-8") as f:
        f.write(f"ADDRESS {TIMS}\nGATEWAY {HOST}\nNAMESERVER {HOST}\n")
    subprocess.run([sys.executable, "tools/mkdisk.py", "build", disk,
                    "build/supervisor.bin", "--text",
                    "SYSTEM.NETWORK=" + config], check=True,
                   stdout=subprocess.DEVNULL)

    m = Machine(disk, network=(TIMS, HOST))
    names = None
    try:
        names = subprocess.Popen(
            ["dnsmasq", "--no-daemon", "--no-resolv", "--no-hosts",
             "--bind-interfaces", "--listen-address=" + HOST,
             "--except-interface=lo", "--pid-file=",
             f"--host-record=chat.example,{HOST}", "--local=/example/"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        echo, chat = serve(Echo), serve(Chat)
        a = Terminal(m)
        a.first_user("alice", "correct horse")
        a.add_user("bob", "bobs password")
        a.key("Clear")

        result = subprocess.run(["ping", "-c", "5", "-i", "0.2", "-s",
                                 "1400", TIMS], capture_output=True,
                                text=True, check=False)
        check("answers a ping", " 0% packet loss" in result.stdout,
              result.stdout)
        s = a.run("net ping chat.example")
        check("looks up a name and pings it", s.count("answers in") == 4, s)
        s = a.run("net lookup nothing.example")
        check("unknown name", "no such host" in s, s)
        s = a.run("net ping 192.168.200.99")
        check("no answer", "no answer" in s, s)

        a.key("Clear")
        a.wait_state("READY")
        a.enter(f"connect chat.example {chat}")
        a.wait("Welcome to the test server")
        a.wait_state("INPUT")
        a.enter("hello there")
        s = a.wait("You said: hello there")
        a.enter("bye")
        s = a.wait("has closed the connection")
        check("a conversation in lines", "Goodbye" in s, s)
        a.key("Clear")
        s = a.run(f"connect {HOST} 1")
        check("connection refused", "refused" in s, s)

        a.key("Clear")
        s = a.run(f"nettest {HOST} {echo} 2000000")
        check("2 MB there and back: " + next(
              (x.split("back, ")[1] for x in s.splitlines()
               if "back, " in x), "?"), "2000000 bytes there and back" in s,
              s)
        b = Terminal(m)
        b.logon("bob", "bobs password")
        a.key("Clear")
        b.key("Clear")
        a.enter(f"nettest {HOST} {echo} 1000000")
        b.enter(f"nettest {HOST} {echo} 1000000")
        a.wait("bytes there and back", 60)
        b.wait("bytes there and back", 60)
        check("two users at once", True)

        a.wait_state("READY")
        a.key("Clear")
        Echo.ended.clear()
        a.enter(f"connect {HOST} {echo}")
        a.wait("Connected to")
        s = b.run("net")
        check("users do not see each other's connections",
              "alice" not in s.lower(), s)
        a.key("PA(1)")
        a.wait("CONNECT was cancelled")
        check("a cancelled program's connection is closed",
              Echo.ended.wait(5))
        s = a.run("net")
        check("and forgotten", "OPEN" not in s and "ENDED" not in s, s)

        before = m.log().count("Service NETWORK ended")
        garbage(5000)
        time.sleep(1)
        a.key("Clear")
        s = a.run(f"nettest {HOST} {echo} 50000")
        check("5000 damaged packets do no harm", "there and back" in s and
              m.log().count("Service NETWORK ended") == before,
              s + m.log()[-400:])

        a.key("Clear")
        a.enter(f"connect {HOST} {echo}")
        a.wait("Connected to")
        b.key("Clear")
        s = b.run("restart network")
        check("restarting it takes a privilege", "not allowed" in s, s)
        a.key("PA(1)")
        a.wait_state("READY")

        # Restart it from a job while a connection is open.
        a.type_script("LATER", ["WAIT 2", "RESTART NETWORK"])
        a.run("submit later")
        a.key("Clear")
        a.enter(f"connect {HOST} {echo}")
        s = a.wait("not running", 10)
        check("a restart ends connections with an error", True)
        m.wait_log("Service NETWORK ended")
        time.sleep(1)
        a.key("Clear")
        s = a.run("net ping " + HOST)
        check("and it comes back", s.count("answers in") == 4, s)

        # Lose one packet in 25, each way.
        a.type_script("LOSSY", [f"ADDRESS {TIMS}", f"GATEWAY {HOST}",
                                "LOSS 25"])
        a.run("copy exec(lossy) system.network")
        a.run("restart network")
        time.sleep(1)
        a.key("Clear")
        a.enter(f"nettest {HOST} {echo} 300000")
        s = a.wait("NETTEST: ", 90)
        check("TCP copes with lost packets: " + next(
              (x.split("back, ")[1] for x in s.splitlines()
               if "back, " in x), "?"), "300000 bytes there and back" in s,
              s)
        a.wait_state("READY")
        a.enter("shutdown")
        m.wait_log("TIMS has shut down")
        m.stop()

        # And with no link at all
        m.network = None
        m.start()
        a = Terminal(m)
        a.logon("alice", "correct horse")
        s = a.run("net ping chat.example")
        check("without a link it says so", "there is no network" in s, s)
        a.close()
    except (TimeoutError, RuntimeError) as error:
        check(str(error).split("\n", maxsplit=1)[0], False, str(error))
        print("\n".join(m.log().splitlines()[-12:]))
    finally:
        if names:
            names.terminate()
        m.remove()
        subprocess.run(["ip", "link", "del", INTERFACE], check=False,
                       stderr=subprocess.DEVNULL)
        shutil.rmtree(folder, ignore_errors=True)
    sys.exit(failed)


main()
