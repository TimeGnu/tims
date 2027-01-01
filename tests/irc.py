#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test IRC against ngIRCd, InspIRCd and a server that misbehaves.

Run by "make check". Needs root, and tests with the servers it finds.
"""
import os
import queue
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

from tls import Authority, trust
from tn3270 import HOST, INTERFACE, Terminal, network_machine

failed = 0


def check(what, good, screen=""):
    global failed
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print("\n".join("      " + x for x in screen.splitlines()))


def find(program):
    return shutil.which(program) or shutil.which(program, path="/usr/sbin")


class Friend:
    """Another client, made of a socket"""

    def __init__(self, nick, port):
        end = time.time() + 10
        while True:
            try:
                self.socket = socket.create_connection((HOST, port), 5)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.1)
        self.socket.settimeout(None)
        self.lines = queue.Queue()
        self.send(f"NICK {nick}")
        self.send(f"USER {nick} 0 * :{nick}")
        threading.Thread(target=self.listen, daemon=True).start()
        self.expect(" 001 ")

    def send(self, line):
        self.socket.sendall(line.encode() + b"\r\n")

    def listen(self):
        with self.socket.makefile("rb") as stream:
            for line in stream:
                line = line.decode().rstrip("\r\n")
                if line.startswith("PING"):
                    self.send("PONG" + line[4:])
                self.lines.put(line)

    def expect(self, text, seconds=10):
        end = time.time() + seconds
        while True:
            try:
                line = self.lines.get(timeout=max(0.01, end - time.time()))
            except queue.Empty:
                raise TimeoutError(f"friend never got: {text}") from None
            if text in line:
                return line


# For encryption, the servers use the port plus this.
SECURE = 100


def start_ngircd(folder, port):
    config = os.path.join(folder, "ngircd.conf")
    with open(config, "w", encoding="utf-8") as f:
        f.write(f"[Global]\nName=irc.example.org\nInfo=Test\n"
                f"Listen={HOST}\nPorts={port}\nMotdPhrase=Good day\n"
                f"ServerUID=nobody\nServerGID=nogroup\n"
                f"[Limits]\nMaxConnectionsIP=0\nMaxNickLength=20\n"
                f"[Options]\nIdent=no\nPAM=no\nDNS=no\n"
                f"[SSL]\nCertFile={folder}/irc.pem\n"
                f"KeyFile={folder}/irc.key\nPorts={port + SECURE}\n")
    return subprocess.Popen([find("ngircd"), "-n", "-f", config],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)


def start_inspircd(folder, port):
    config = os.path.join(folder, "inspircd.conf")
    with open(config, "w", encoding="utf-8") as f:
        f.write(f"""
<server name="irc.example.org" description="Test" network="Test">
<admin name="Test" nick="test" email="test@example.org">
<bind address="{HOST}" port="{port}" type="clients">
<module name="ssl_gnutls">
<sslprofile name="tls" provider="gnutls" certfile="{folder}/irc.pem"
 keyfile="{folder}/irc.key" hash="sha256">
<bind address="{HOST}" port="{port + SECURE}" type="clients" sslprofile="tls">
<connect name="main" allow="*" timeout="60" localmax="50" globalmax="50"
 resolvehostnames="no" commandrate="100000" fakelag="no" useident="no">
<files motd="/dev/null">
<pid file="{folder}/inspircd.pid">
<log method="file" type="*" level="default" target="{folder}/inspircd.log">
""")
    os.chmod(folder, 0o777)
    return subprocess.Popen([find("inspircd"), "--nofork", "--runasroot",
                             "--config", config],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)


def converse(name, start, folder, port, secure, a, b):
    """One conversation with everything in it"""
    server = start(folder, port)
    try:
        bob = Friend("bob", port)
        bob.send("JOIN #tims")
        bob.expect("JOIN")
        bob.send("MODE #tims -t")   # anyone may set the topic
        bob.send("TOPIC #tims :Big iron")

        def irc(t, rest=""):
            t.wait_state("READY")
            t.key("Clear")
            t.wait_state("READY")
            if secure:
                t.enter(f"irc {HOST}:{port + SECURE} {rest}")
                t.wait("Connected and encrypted.")
            else:
                t.enter(f"irc {HOST}:{port} plain {rest}")
                t.wait("Connected, but not encrypted.")

        irc(a)
        a.wait("alice")
        time.sleep(0.5)
        a.enter("/join #tims")
        bob.expect("alice!")
        s = a.wait("2 people are here")
        check(f"{name}: joining a channel", "#tims: Big iron" in s, s)

        a.enter("Hello, café: 100% \\ [ok] {~}")
        s = bob.expect("PRIVMSG #tims")
        check("what we say arrives as we typed it",
              s.endswith(":Hello, café: 100% \\ [ok] {~}"), s)
        bob.send("PRIVMSG #tims :Grüße \x02bold\x02 \x0304,01red\x03 "
                 "“quoted” – done… 😀 €5")
        s = a.wait("done")
        check("what others say, without their colors",
              '<bob> Grüße bold red "quoted" - done... ? EUR5' in s, s)

        # Somebody speaks while we type. Nothing we typed may be lost.
        a.type("I was in the middle ")
        for i in range(5):
            bob.send(f"PRIVMSG #tims :interruption {i}")
        a.wait("interruption 4")
        a.type("of a sentence")
        bob.send("PRIVMSG #tims :and another")
        a.wait("and another")
        a.enter()
        s = bob.expect("PRIVMSG #tims")
        check("typing is not disturbed by others",
              s.endswith(":I was in the middle of a sentence"), s)
        long = " ".join(f"word{i}" for i in range(22))
        a.enter(long)
        s = bob.expect("PRIVMSG #tims")
        check("a text of two rows", s.endswith(":" + long), s)
        a.type("half a thought")
        a.key("PF(10)")
        a.wait(f"[1 {HOST}]")
        a.key("PF(11)")
        a.wait("[2 #tims]")
        a.enter()
        s = bob.expect("PRIVMSG #tims")
        check("nor by looking at another window",
              s.endswith(":half a thought"), s)

        bob.send("PRIVMSG #tims :\x01ACTION waves\x01")
        s = a.wait("* bob waves")
        a.enter("/me waves back")
        s = bob.expect("ACTION")
        check("doing something", "\x01ACTION waves back\x01" in s, s)

        bob.send("PRIVMSG alice :A word in private")
        s = a.wait("3 bob!!")
        a.enter("/3")
        s = a.wait("<bob> A word in private")
        a.enter("Yes?")
        s = bob.expect("PRIVMSG bob")
        check("a private talk", s.endswith(":Yes?"), s)
        a.enter("/2")
        a.wait("[2 #tims]")

        irc(b, "alice")             # she has that name already
        b.wait("alice_")
        time.sleep(0.5)
        b.enter("/join #tims")
        a.wait("alice_ has joined")
        b.wait("3 people are here")
        b.enter("Hello from the next terminal")
        s = a.wait("<alice_> Hello from the next terminal")
        check("two of us, and a name that is taken", True)
        b.enter("/nick carol")
        s = a.wait("alice_ is now carol")
        b.enter("/names")
        b.wait("In #tims:")
        a.enter("/topic Bigger iron")
        s = b.wait("alice sets the topic: Bigger iron")
        check("names and topics", "#tims: Bigger iron" in
              s.splitlines()[0], s)
        bob.send("KICK #tims carol :too loud")
        s = b.wait("bob put carol out: too loud")
        a.wait("bob put carol out")
        b.enter("/join #tims")
        b.wait("3 people are here")
        check("thrown out, and back again", True)
        b.enter("/quit Good night")
        s = a.wait("carol has gone")
        check("leaving", "Good night" in s, s)
        b.wait_state("READY")

        a.enter("/msg nobodyhere hello")
        a.wait("[2 #tims]")
        s = a.wait("No such nick")
        a.enter("/frobnicate")
        s = a.wait("nknown command")
        check("mistakes are explained", True)
        bob.send("PRIVMSG alice :\x01VERSION\x01")
        s = bob.expect("NOTICE bob")
        check("programs may ask who we are", "VERSION TIMS" in s, s)

        # The server dies and comes back.
        a.enter("/2")
        server.kill()
        server.wait()
        s = a.wait("Disconnected")
        a.enter("Is anybody there?")
        s = a.wait("Not connected")
        a.enter("/reconnect")
        s = a.wait("* 192.168.200.1: ", 30)
        server = start(folder, port)
        bob = Friend("bob", port)
        a.enter("/reconnect")
        a.wait("You are in #tims", 30)
        bob.send("JOIN #tims")
        s = a.wait("bob has joined")
        check("a server that dies, and coming back to our channels", True)
        a.enter("/part")
        bob.expect("PART")
        a.key("PF(3)")
        bob.send("JOIN #tims")
        a.wait_state("READY")
        check("and goodbye", True)
    finally:
        server.kill()
        server.wait()


def misbehave(a):
    """A server that sends what it likes"""
    listener = socket.create_server((HOST, 0))
    port = listener.getsockname()[1]
    a.wait_state("READY")
    a.key("Clear")
    a.wait_state("READY")
    a.enter(f"irc {HOST}:{port} plain")
    peer, _ = listener.accept()
    peer.settimeout(10)
    stream = peer.makefile("rb")
    a.wait("Connected")

    def send(data):
        peer.sendall(data.encode() if isinstance(data, str) else data)

    def alive(what):
        """It still answers the server and the user."""
        send("PING :are you there\r\n")
        try:
            while b"PONG :are you there" not in stream.readline():
                pass
            good = True
        except TimeoutError:
            good = False
        check(what, good, a.text())

    send("PING :early\r\n:s 001 alice :Hi\r\n")
    alive("a question before the welcome")
    send(":alice!a@b JOIN #big\r\n")
    a.wait("[2 #big]")
    for i in range(0, 5000, 20):
        send(":s 353 alice = #big :" + " ".join(
            "@+user%d" % n for n in range(i, i + 20)) + "\r\n")
    send(":s 366 alice #big :End\r\n")
    a.wait("3000 people are here", 60)
    alive("a channel of 5000 people")
    send("".join(f":u{i}!a@b PRIVMSG #big :line {i}\r\n"
                 for i in range(20000)) +
         ":u!a@b PRIVMSG #big :the last of them\r\n")
    a.wait("the last of them", 60)
    alive("20000 lines at once")
    a.key("PF(7)")
    s = a.text()
    send(":u!a@b PRIVMSG #big :one more\r\n" * 5)
    alive("lines while we look back")
    check("which do not move what we look at", s == a.text(), a.text())
    check("and we see that there is more", "more below" in s, s)
    a.key("PF(8)")
    a.key("PF(8)")
    a.wait("one more")
    send(b"x" * 300000 + b"\r\n")
    alive("a line without an end")
    send(os.urandom(200000).replace(b"\n", b"") + b"\r\n")
    send("\r\n".join(["", " ", ":", ": ", ":x", "@", "@a", ":a :b", "JOIN",
                      "PART", "KICK", "NICK", "PRIVMSG", "NOTICE", "MODE",
                      "TOPIC", "QUIT", "INVITE", "ERROR", "001x", "353",
                      "366", "332", "433", "999", "PRIVMSG #big",
                      ":a PRIVMSG alice :\x01", ":a PRIVMSG alice :\x01\x01",
                      ":a PRIVMSG alice :\x01ACTION ", ":a PRIVMSG",
                      "PRIVMSG " + " ".join("x" * 40)]) + "\r\n")
    alive("nonsense")
    send("".join(f":stranger{i}!a@b PRIVMSG alice :hello\r\n"
                 for i in range(100)))
    alive("a hundred strangers")
    send(":" + "n" * 400 + "!a@b PRIVMSG alice :" + "\x03" * 400 + "\r\n:" +
         "é" * 200 + " PRIVMSG #big :" + "€" * 150 + "\xff\r\n")
    alive("names and texts that are too long")
    a.enter("/2")
    a.wait("[2 #big]")
    a.key("Clear")
    s = a.wait("PF3=Quit")
    check("an empty screen fills again", "[2 #big]" in s, s)
    peer.shutdown(socket.SHUT_RDWR)
    stream.close()
    peer.close()
    a.wait("Disconnected")
    a.key("PF(3)")
    a.wait_state("READY")
    listener.close()


def main():
    servers = [(n, s) for n, s in (("ngircd", start_ngircd),
                                   ("inspircd", start_inspircd)) if find(n)]
    if os.geteuid() != 0 or not servers:
        print("--    IRC tests skipped: they need root and an IRC server")
        return
    folder = tempfile.mkdtemp()
    os.chmod(folder, 0o755)
    m = None
    try:
        m = network_machine(folder)
        a = Terminal(m)
        a.first_user("alice", "correct horse")
        a.add_user("bert", "battery staple")
        b = Terminal(m)
        b.logon("bert", "battery staple")
        ca = Authority(folder)
        ca.sign("irc", [HOST])
        subprocess.run(f"chmod 644 {folder}/irc.*", shell=True, check=True)
        trust(a, [ca])
        for i, (name, start) in enumerate(servers):
            converse(name + ", encrypted", start, folder, 6667 + i, True,
                     a, b)
        name, start = servers[0]
        converse(name, start, folder, 6669, False, a, b)
        misbehave(a)
        a.key("Clear")
        s = a.run(f"irc {HOST}:9")
        check("a server that is not there", "READY (8)" in s, s)
        a.key("Clear")
        s = a.run(f"irc {HOST} no,such,name")
        check("an impossible name", "Usage" in s, s)
        a.key("Clear")
        s = a.run("jobs")
        check("and TIMS is well", "ABEND" not in s, s)
    except (TimeoutError, RuntimeError, OSError) as error:
        check(str(error).split("\n", maxsplit=1)[0], False, str(error))
    finally:
        if m:
            m.remove()
        subprocess.run(["ip", "link", "del", INTERFACE], check=False,
                       stderr=subprocess.DEVNULL)
        shutil.rmtree(folder, ignore_errors=True)
    sys.exit(failed)


if __name__ == "__main__":
    main()
