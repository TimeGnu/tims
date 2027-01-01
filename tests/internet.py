#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test mail to and from the internet.

Run by "make check". First with Postfix and Dovecot, if they are there, and
then with servers of our own that hold us to the RFCs and fail whenever it
hurts. Needs root for the network.
"""
import base64
import email
import email.policy
import hashlib
import hmac
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from mailservers import Dovecot, Postfix, find
from tls import Authority, trust
from tn3270 import HOST, INTERFACE, Terminal, network_machine

PASSWORD = "tanstaaf und Käse"
failed = 0


def check(what, good, screen=""):
    global failed
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print("\n".join("      " + x for x in str(screen).splitlines()))


def squeeze(screen):
    """Lines may break anywhere."""
    return "".join(screen.split())


# ---- A server of our own ---------------------------------------------------

class Server:
    """Accepts connections one after another and has talk() deal with them."""

    def __init__(self):
        self.listener = socket.create_server((HOST, 0))
        self.port = self.listener.getsockname()[1]
        self.sins = []              # what the client did against the rules
        self.commands = []
        self.sessions = 0
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                self.peer, _ = self.listener.accept()
            except OSError:
                return
            self.peer.settimeout(30)
            self.stream = self.peer.makefile("rb")
            self.sessions += 1
            self.encrypted = False
            try:
                self.talk()
            except (OSError, ConnectionError, EOFError):
                pass
            self.drop()

    def encrypt(self):
        """After STARTTLS or STLS"""
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(self.how["tls"])
        self.stream.close()
        self.peer = context.wrap_socket(self.peer, server_side=True)
        self.stream = self.peer.makefile("rb")
        self.encrypted = True

    def drop(self):
        for action in (lambda: self.peer.shutdown(socket.SHUT_RDWR),
                       self.stream.close, self.peer.close):
            try:
                action()
            except OSError:
                pass

    def send(self, data):
        self.peer.sendall(data if isinstance(data, bytes) else
                          data.encode("latin-1") + b"\r\n")

    def line(self):
        """Read a line, and see that it ends as it must."""
        data = self.stream.readline()
        if not data:
            raise EOFError
        if not data.endswith(b"\r\n") or b"\r" in data[:-2]:
            self.sins.append(f"line end: {data!r}")
        return data.rstrip(b"\r\n")

    def command(self, longest):
        data = self.line()
        if len(data) + 2 > longest:
            self.sins.append(f"too long: {data!r}")
        if any(c > 126 or c < 32 for c in data):
            self.sins.append(f"not printable ASCII: {data!r}")
        self.commands.append(data.decode("latin-1"))
        return self.commands[-1]

    def count(self, prefix):
        return sum(x.startswith(prefix) for x in self.commands)

    def clear(self):
        self.commands.clear()


class Smtp(Server):
    """SMTP, as strict as RFC 5321 allows"""

    def __init__(self, **how):
        self.how = {"greeting": ["220 smtp.example.net ready"],
                    "ehlo": ["250-smtp.example.net", "250-SIZE 100000",
                             "250-8BITMIME", "250 HELP"],
                    "rcpt": {}, "mail": "250 fine", "data": "354 go on",
                    "end": "250 got it", "most": 100}
        self.how.update(how)
        self.got = []               # (recipients, bytes)
        super().__init__()

    def auth(self, text):
        words = text.split()
        if words[1] == "CRAM-MD5":
            challenge = b"<1896.697170952@postoffice.example.net>"
            self.send("334 " + base64.b64encode(challenge).decode())
            user, digest = base64.b64decode(self.command(12290)).split()
            good = user == b"alice" and digest.decode() == hmac.new(
                PASSWORD.encode(), challenge, "md5").hexdigest()
        elif words[1] == "PLAIN":
            good = (base64.b64decode(words[2]) ==
                    b"\0alice\0" + PASSWORD.encode())
        else:
            self.send("334 VXNlcm5hbWU6")
            user = base64.b64decode(self.command(12290))
            self.send("334 UGFzc3dvcmQ6")
            good = (user == b"alice" and base64.b64decode(
                self.command(12290)) == PASSWORD.encode())
        self.send("235 2.7.0 welcome" if good and not self.how.get("deny")
                  else "535 5.7.8 that is not the password")

    def talk(self):
        hello = mail = False
        people = []
        for x in self.how["greeting"]:
            self.send(x)
        while True:
            text = self.command(512)
            verb = text.upper()
            if self.how.get("drop") and verb.startswith(self.how["drop"]):
                del self.how["drop"]
                return
            if verb == "STARTTLS":
                if self.encrypted or not self.how.get("tls"):
                    self.sins.append("STARTTLS out of order")
                if self.how.get("no_tls"):
                    self.send("454 4.7.0 not now")
                    continue
                self.send(b"220 go ahead\r\n" + self.how.get("smuggle", b""))
                self.encrypt()
                hello = mail = False
            elif verb.startswith("EHLO "):
                if not re.fullmatch(r"EHLO \[192\.168\.200\.2\]", text):
                    self.sins.append(f"who is that? {text}")
                if self.how.get("tls") and not self.encrypted:
                    self.send("250-smtp.example.net")
                    self.send("250-AUTH PLAIN")
                    self.send("250 STARTTLS")
                    hello = True
                    continue
                for x in self.how["ehlo"]:
                    self.send(x)
                hello = self.how["ehlo"][-1].startswith("250")
            elif verb.startswith("HELO "):
                hello = True
                self.send("250 hello")
            elif verb.startswith("AUTH "):
                if mail or not hello:
                    self.sins.append("AUTH out of order")
                self.auth(text)
            elif verb.startswith("MAIL "):
                if mail or not hello:
                    self.sins.append("MAIL out of order")
                m = re.fullmatch(r"MAIL FROM:<[^<> ]+@[^<> ]+>"
                                 r"( SIZE=(\d+))?", text)
                if not m:
                    self.sins.append(f"syntax: {text}")
                elif m[1] and not any("SIZE" in x.upper() for x in self.how["ehlo"]):
                    self.sins.append("SIZE was not on offer")
                self.size = int(m[2]) if m and m[2] else None
                self.send(self.how["mail"])
                mail = self.how["mail"].startswith("2")
                people = []
            elif verb.startswith("RCPT "):
                m = re.fullmatch(r"RCPT TO:<([^<> ]+@[^<> ]+)>", text)
                if not m or not mail:
                    self.sins.append(f"syntax or order: {text}")
                    return
                answer = self.how["rcpt"].get(m[1], "250 fine")
                if answer.startswith("2"):
                    if len(people) == self.how["most"]:
                        answer = "452 4.5.3 too many"
                    else:
                        people.append(m[1])
                self.send(answer)
            elif verb == "DATA":
                if not people:
                    self.sins.append("DATA for nobody")
                self.send(self.how["data"])
                if self.how["data"].startswith("354"):
                    self.message(people)
                    if self.how.get("drop") == "END":
                        del self.how["drop"]
                        return
                    self.send(self.how["end"])
                mail = False
            elif verb == "RSET":
                mail = False
                self.send("250 as you wish")
            elif verb == "QUIT":
                self.send("221 goodbye")
                return
            else:
                self.sins.append(f"what is {text}?")
                self.send("500 what?")

    def message(self, people):
        lines = []
        while True:
            x = self.line()
            if x == b".":
                break
            if len(x) > 998:
                self.sins.append("a line of more than 998")
            if x.startswith(b"."):
                if not x.startswith(b".."):
                    self.sins.append(f"a period that is not doubled: {x!r}")
                x = x[1:]
            if any(c > 126 or (c < 32 and c != 9) for c in x):
                self.sins.append(f"not plain ASCII: {x!r}")
            lines.append(x)
        data = b"\r\n".join(lines) + b"\r\n"
        if self.size is not None and self.size != len(data):
            self.sins.append(f"SIZE={self.size}, but {len(data)} came")
        self.got.append((people, data))


class Pop3(Server):
    """POP3, which also does what it should not"""

    def __init__(self, messages=(), **how):
        self.messages = dict(messages)  # unique identifier -> bytes
        self.how = {"stamp": "<1896.697170952@dbc.mtview.ca.us>",
                    "capa": ["TOP", "UIDL", "USER", "SASL CRAM-MD5"],
                    "methods": {"APOP"}, "refuse": set()}
        self.how.update(how)
        super().__init__()

    def many(self, lines):
        self.send(b"+OK here it comes\r\n")
        for x in lines:
            self.send(x)
        self.send(".")

    def talk(self):
        stamp = self.how["stamp"]
        self.send("+OK POP3 server ready " + stamp)
        inside = False
        user = None
        ids = list(self.messages)
        gone = set()
        while True:
            text = self.command(255)
            verb, _, rest = text.partition(" ")
            verb = verb.upper()
            n = int(rest.split()[0]) if verb in (
                "RETR", "DELE", "TOP") else 0
            if self.how.get("drop") == text:
                del self.how["drop"]
                return
            if verb == "STLS":
                if self.encrypted or inside or not self.how.get("tls"):
                    self.sins.append("STLS out of order")
                self.send(b"+OK go ahead\r\n" + self.how.get("smuggle",
                                                              b""))
                self.encrypt()
            elif verb == "CAPA":
                if self.how.get("tls") and not self.encrypted:
                    self.many(["STLS", "USER", "SASL PLAIN CRAM-MD5"])
                elif self.how["capa"] is None:
                    self.send("-ERR what?")
                else:
                    self.many(self.how["capa"])
            elif verb == "QUIT":
                self.send("+OK goodbye")
                for i in gone:          # only now
                    self.messages.pop(ids[i - 1], None)
                return
            elif not inside:
                if verb == "APOP":
                    good = rest == "alice " + hashlib.md5(
                        stamp.encode() + PASSWORD.encode()).hexdigest()
                elif verb == "AUTH":
                    challenge = b"<1.2@example.net>"
                    self.send("+ " + base64.b64encode(challenge).decode())
                    answer = base64.b64decode(self.command(255))
                    good = answer == b"alice " + hmac.new(
                        PASSWORD.encode(), challenge,
                        "md5").hexdigest().encode()
                elif verb == "USER":
                    user = rest
                    self.send("+OK and the password?")
                    continue
                elif verb == "PASS":
                    # It is the only command that may have such letters.
                    self.sins = [x for x in self.sins if "PASS" not in x]
                    good = user == "alice" and rest.encode(
                        "latin-1") == PASSWORD.encode()
                else:
                    self.sins.append(f"{text} before we know who it is")
                    good = False
                inside = good and verb in self.how["methods"]
                self.send("+OK welcome" if inside else
                          self.how.get("no", "-ERR permission denied"))
            elif verb == "STAT":
                self.send(self.how.get("stat", "+OK %d %d" % (
                    len(ids), sum(map(len, self.messages.values())))))
            elif verb == "LIST":
                self.many(f"{i + 1} {len(self.messages[x])}"
                          for i, x in enumerate(ids))
            elif verb == "UIDL":
                if self.how.get("uidl", True):
                    self.many(f"{i + 1} {x.split('#')[0]}"
                              for i, x in enumerate(ids))
                else:
                    self.send("-ERR what?")
            elif n in gone or n > len(ids) or ids[n - 1] in \
                    self.how["refuse"]:
                self.send("-ERR no such message")
            elif verb == "DELE":
                gone.add(n)
                self.send("+OK deleted")
            elif verb in ("RETR", "TOP"):
                data = self.messages[ids[n - 1]]
                if verb == "TOP":
                    data = data[:data.index(b"\r\n\r\n") + 4]
                if self.how.get("half") == n:
                    del self.how["half"]
                    self.send(b"+OK\r\n" + data[:len(data) // 2])
                    return
                # Only after CR LF does a line begin.
                data = re.sub(rb"(^|\r\n)\.", rb"\1..", data)
                self.send(b"+OK\r\n" + data + b".\r\n")
            else:
                self.sins.append(f"what is {text}?")
                self.send("-ERR what?")


# ---- The user --------------------------------------------------------------

def account(t, smtp=None, pop3=None, clear=False, keep=True,
            encrypt=None):
    """Write the account without all those questions."""
    t.wait_state("READY")
    t.key("Clear")
    t.wait_state("READY")
    t.enter("input mail.account")
    for line in ("ADDRESS alice@example.org", "NAME Zoë Example",
                 f"SMTP {HOST}:{smtp.port}" if smtp else "SMTP",
                 f"POP3 {HOST}:{pop3.port}" if pop3 else "POP3",
                 "USER alice", "PASSWORD " + PASSWORD,
                 "CLEARTEXT " + ("YES" if clear else "NO"),
                 "KEEP " + ("YES" if keep else "NO"),
                 # Without this it is an account from before encryption.
                 "ENCRYPT " + encrypt if encrypt else "* Old", "."):
        t.wait_state("INPUT")
        t.enter(line)
        time.sleep(0.05)
    t.wait_state("READY")


def options(t, **values):
    t.wait_state("READY")
    t.enter("input system.mail")
    for name, value in values.items():
        t.wait_state("INPUT")
        t.enter(f"{name.upper()} {value}")
        time.sleep(0.05)
    t.wait_state("INPUT")
    t.enter(".")
    t.wait_state("READY")


def clear(t):
    t.wait_state("READY")
    t.key("Clear")
    t.wait_state("READY")


def mail_check(t):
    clear(t)
    t.enter("mail check")
    t.wait("Exchanging mail")
    time.sleep(0.2)
    end = time.time() + 60
    while not t.screen()[21][1:].startswith("READY"):
        if time.time() > end:
            raise TimeoutError("MAIL CHECK never ended\n" + t.text())
        time.sleep(0.05)
    return t.text()


def write(t, to, subject, lines, headers=()):
    """Send a dataset with MAIL SEND, or with headers of its own."""
    clear(t)
    t.enter("input letter")
    for line in lines + ["."]:
        t.wait_state("INPUT")
        t.enter(line)
        time.sleep(0.05)
    t.wait_state("READY")
    t.run("assign input letter")
    return t.run(f"mail send {to} {subject}")


def mailbox(t):
    """The mailbox as MAIL lists it on a terminal"""
    clear(t)
    t.enter("mail")
    s = t.wait("MAIL FOR")
    time.sleep(0.2)
    s = t.text()
    t.key("PF(3)")
    t.wait_state("READY")
    return s


def empty_mailbox(t):
    """Delete everything in it."""
    clear(t)
    t.enter("mail")
    t.wait("MAIL FOR")
    for _ in range(30):
        time.sleep(0.2)
        rows = sum(x.startswith(" _") for x in t.screen())
        if not rows:
            break
        for _ in range(rows):
            t.type("d")
            t.key("Tab")
        t.enter()
    t.key("PF(3)")
    t.wait_state("READY")


def message(subject, text="Hello.\r\n", sender="Jürgen <j@example.net>",
            extra=""):
    return (f"From: {sender}\r\nTo: alice@example.org\r\n"
            f"Subject: {subject}\r\nDate: Thu, 31 Dec 2026 12:00:00 +0100\r\n"
            f"{extra}\r\n{text}").encode()


# ---- Real servers ----------------------------------------------------------

def with_real_servers(a, b, folder):
    dovecot = Dovecot(folder, 110, f"{folder}/mail")
    postfix = None
    try:
        postfix = Postfix(folder, 587, dovecot, f"{folder}/mail")
        a.enter("mail setup")
        for question, answer in (
                ("Your address", "not an address"),
                ("not a proper address", "alice@example.org"),
                ("Your name", "Zoë Example"),
                ("Insist on encrypted", ""),
                ("SMTP", HOST), ("POP3", HOST),
                ("User name there", "alice")):
            a.wait(question)
            a.wait_state("INPUT")
            a.enter(answer)
            time.sleep(0.2)
        a.wait("Password there")
        a.wait_state("PASSWORD")
        a.enter(PASSWORD)
        a.wait_state("INPUT")
        a.enter()
        time.sleep(0.3)
        s = a.wait("Saved")
        check("MAIL SETUP hides the password", PASSWORD not in s, s)
        s = mail_check(a)
        check("an empty mailbox, by TLS", "OK, 0 new, TLSv1.3" in s, s)

        # To others, with a text that needs care
        s = write(a, "bert@example.org,carol@example.org", "Käse und Brot",
                  [".hidden", "From here", "Grüße = gut"])
        m, data = dovecot.wait_message("bert", "Brot")
        dovecot.wait_message("carol", "Brot")
        check("a message to two", m["Subject"] == "Käse und Brot" and
              m["From"].addresses[0].display_name == "Zoë Example" and
              [x.addr_spec for x in m["To"].addresses] ==
              ["bert@example.org", "carol@example.org"], data)
        check("its text", m.get_content() ==
              ".hidden\nFrom here\nGrüße = gut\n", data)
        check("nothing that Python's parser objects to", not m.defects and
              not any(m[h].defects for h in m.keys()), data)
        check("encrypted from the start", "TLSv1.3" in postfix.log() and
              "sasl_method=PLAIN" in postfix.log(), postfix.log())
        check("Postfix has no complaint", not re.search(
            "warning: (?!.*does not resolve)|error:|improper|syntax",
            postfix.log()), postfix.log())

        # An answer, as another mail program writes it
        r = email.message.EmailMessage()
        r["From"] = "Bert Müller <bert@example.org>"
        r["Reply-To"] = "Bert at work <carol@example.org>"
        r["To"] = "alice@example.org"
        r["Subject"] = "Re: Käse und Brot"
        r["Message-ID"] = "<answer.1@example.org>"
        r["In-Reply-To"] = m["Message-ID"]
        r["References"] = m["Message-ID"]
        r.set_content("Schön!\n.\nBis später\n")
        r.add_alternative("<p>Schön!</p>", subtype="html")
        r.add_attachment(bytes(range(256)) * 200, maintype="image",
                         subtype="png", filename="Foto.png")
        dovecot.drop("alice", r.as_bytes(
            policy=email.policy.default.clone(linesep="\r\n")))
        s = mail_check(a)
        check("an answer comes", "OK, 1 new" in s and
              "Mail from bert@example.org: Re: Käse und Brot" in s, s)
        check("encrypted as well", "TLS" in dovecot.log() and "rip=" in
              dovecot.log(), dovecot.log())
        s = mail_check(a)
        check("and only once", "OK, 0 new" in s, s)
        clear(a)
        a.enter("mail")
        a.wait("MAIL FOR ALICE")
        a.enter("s")
        s = a.wait("MESSAGE 1")
        check("read it", "From: Bert Müller <bert@example.org>" in s and
              "Schön!\n .\n Bis später" in s and "<p>" not in s and
              "[Part 2: Foto.png, image/png, 51200 bytes" in s, s)
        a.key("PF(9)")
        s = a.wait("Received: from 192.168.200.1")
        check("all of it, if one wants", "MIME-Version" in s or
              "Content-Type" in s, s)
        a.key("PF(5)")
        s = a.wait("NEW MESSAGE")
        check("a reply goes where they want it", "carol@example.org" in s and
              "Re: Käse und Brot" in s and "Re: Re:" not in s, s)
        a.enter()
        s = a.wait("Command ===>")
        check("with the text quoted, in the editor", "> Schön!" in s and
              "carol@example.org wrote:" in s and "MIME" not in s, s)
        a.do("MoveCursor(2,8)")
        a.type("Ça va")
        a.do("EraseEOF()")
        a.enter()
        time.sleep(0.3)
        a.key("PF(3)")
        a.wait("PF5 sends it")
        a.key("PF(5)")
        a.wait("Sent to carol@example.org")
        m2, data = dovecot.wait_message("carol", "Re:")
        check("the thread goes on", m2["In-Reply-To"] ==
              "<answer.1@example.org>" and m2["References"].split() ==
              [m["Message-ID"], "<answer.1@example.org>"], data)
        check("what was typed in the editor",
              m2.get_content().startswith("Ça va\n"), m2.get_content())
        a.key("PF(3)")
        a.wait("MAIL FOR ALICE")
        a.key("PF(3)")
        s = a.run("mail save 1 2 photo")
        check("save the file", "51200 bytes written to ALICE.PHOTO" in s, s)

        # The same servers by other ways
        class Port:
            def __init__(self, port):
                self.port = port

        account(a, smtp=Port(587), pop3=Port(110), encrypt="YES")
        write(a, "bert@example.org", "By STARTTLS", ["Hi"])
        s = mail_check(a)
        dovecot.wait_message("bert", "By STARTTLS")
        check("STARTTLS and STLS", "OK, TLSv1.3" in s and
              "new, TLSv1.3" in s, s)
        account(a, smtp=Port(587), pop3=Port(110), encrypt="NO")
        s = mail_check(a)
        check("which we use even if nobody insists", "new, TLSv1.3" in s, s)

        # Someone here and someone there
        s = write(a, "bert,bert@example.org", "Both of you", ["Hi"])
        s = b.wait("Mail from ALICE: Both of you")
        m, data = dovecot.wait_message("bert", "Both")
        check("one message for here and elsewhere", b"BERT" not in
              data.split(b"\r\n\r\n")[0].upper().replace(
                  b"BERT@EXAMPLE.ORG", b""), data)

        # Who is not there
        s = write(a, "nobody@example.org", "Is anybody there?", ["Hello?"])
        s = a.wait("Mail not delivered", 30)
        s = mailbox(a)
        check("a report if someone does not exist", "POST" in s and
              "Not delivered: Is anybody" in s, s)
        s = a.run("mail queue")
        check("and nothing stays behind", "Nothing waits" in s, s)

        # The server is away for a while.
        postfix.stop()
        write(a, "bert@example.org", "Patience", ["It will arrive"])
        s = a.wait("Mail waits to be sent", 30)
        a.wait_state("READY")
        clear(a)
        s = a.run("mail queue")
        check("a server that is down", "TO bert@example.org" in s and
              "1 waiting" in s, s)
        postfix.start()
        s = mail_check(a)
        m, data = dovecot.wait_message("bert", "Patience")
        check("and up again", "Sending" in s and "OK" in s, s)

        # For what is in the mailbox elsewhere
        dovecot.empty("alice")
        for i in range(60):
            dovecot.drop("alice", message(f"Number {i}", f"{i}\r\n" * i))
        s = mail_check(a)
        check("60 messages", "OK, 60 new" in s and "and 55 more" in s, s)
        empty_mailbox(a)
        return dovecot
    finally:
        try:
            if postfix:
                postfix.stop()
        except subprocess.CalledProcessError:
            pass                # it was not running
        finally:
            dovecot.stop()


# ---- SMTP, by the book -----------------------------------------------------

def smtp_tests(a):
    options(a, retry=30, giveup=5, collect=1000, largest=100)
    server = Smtp()

    def use(**how):
        """A new server with new habits, and no mail waiting."""
        nonlocal server
        sins.extend(server.sins)
        server.listener.close()
        server = Smtp(**how)
        account(a, smtp=server)

    sins = []
    use()
    long = "word " * 15 + "x"
    write(a, "one@example.net", "Plain and long", ["A line", "..", long])
    mail_check(a)
    data = server.got[-1][1]
    check("plain text goes as it is", b"Content-Transfer-Encoding: 7bit" in
          data and data.endswith(b"\r\n\r\nA line\r\n..\r\n" +
                                 long.encode() + b"\r\n"), data)
    check("no password if nobody asks", server.count("AUTH") == 0)

    use(ehlo=["500 EHLO? never heard of it"])
    write(a, "one@example.net", "Old", ["Hello"])
    mail_check(a)
    check("a server from before EHLO", server.count("HELO") == 1 and
          len(server.got) == 1 and not server.size, server.commands)

    use(greeting=["220-a long", "220-", "220 greeting"], mail="250",
        ehlo=["250-x", "250-size", "250 auth"], data="354", end="299 ok")
    write(a, "one@example.net", "Odd", ["Hello"])
    s = mail_check(a)
    check("replies without text, and codes that nobody knows",
          len(server.got) == 1 and "OK" in s, s)

    use(ehlo=["250-x", "250 AUTH CRAM-MD5 PLAIN LOGIN"])
    write(a, "one@example.net", "Proof", ["Hello"])
    mail_check(a)
    check("CRAM-MD5 first", server.count("AUTH CRAM-MD5") == 1 and
          len(server.got) == 1, server.commands)

    use(ehlo=["250-x", "250 AUTH PLAIN LOGIN"])
    write(a, "one@example.net", "Secret", ["Hello"])
    s = mail_check(a)
    check("the password is not sent without leave",
          server.count("AUTH") == 0 and not server.got and
          "doesnotallow" in squeeze(s), s)
    account(a, smtp=server, clear=True)
    s = mail_check(a)
    check("but with it, by PLAIN", server.count("AUTH PLAIN ") == 1 and
          len(server.got) == 1, s)
    use(ehlo=["250-x", "250-AUTH=LOGIN", "250 AUTH LOGIN"])
    account(a, smtp=server, clear=True)
    write(a, "one@example.net", "Login", ["Hello"])
    mail_check(a)
    check("or LOGIN", len(server.got) == 1, server.commands)

    use(ehlo=["250-x", "250 AUTH CRAM-MD5"], deny=True)
    write(a, "one@example.net", "Denied", ["Hello"])
    s = mail_check(a)
    check("a wrong password: the message waits", "notthepassword" in
          squeeze(s) and server.count("MAIL") == 0 and
          "TO one@" in a.run("mail queue"), s)
    server.how["deny"] = False
    mail_check(a)
    check("until it is right", len(server.got) == 1)

    # Each recipient has a fate of their own.
    use(rcpt={"bad@example.net": "550 5.1.1 no such person",
              "busy@example.net": "451 4.2.1 try later"})
    empty_mailbox(a)
    write(a, "good@example.net,bad@example.net,busy@example.net", "Fates",
          ["Hello"])
    a.wait("Mail not delivered: Fates", 30)
    a.wait_state("READY")
    clear(a)
    s = a.run("mail queue")
    check("one gets it, one never, and one later",
          [x[0] for x in server.got] == [["good@example.net"]] and
          "TO busy@" in s and "TO good@" not in s and "TO bad@" not in s, s)
    clear(a)
    s = a.run("mail read 1")
    check("the report says who and why", "bad@example.net" in s and
          "no such person" in s and "busy@" not in s.split("This is")[0], s)
    server.clear()
    time.sleep(25)
    check("we do not try again too soon", not server.commands,
          server.commands)
    del server.how["rcpt"]["busy@example.net"]
    mail_check(a)
    check("the last one gets it, and nobody gets it twice",
          [x[0] for x in server.got] == [["good@example.net"],
                                         ["busy@example.net"]])
    ids = {re.search(rb"Message-ID: (\S+)", x[1])[1] for x in server.got}
    check("as the same message", len(ids) == 1, ids)

    use(most=3)
    write(a, ",".join(f"p{i}@example.net" for i in range(8)), "Many",
          ["Hello"])
    mail_check(a)
    check("three at a time, if it wants no more",
          [len(x[0]) for x in server.got] == [3, 3, 2], server.got)

    use(data="554 5.7.1 no")
    write(a, "one@example.net", "Refused", ["Hello"])
    a.wait("Mail not delivered: Refused", 30)
    check("no text unless it says 354", not server.got and not server.sins,
          server.sins)
    use(end="554 5.6.0 I do not like it")
    write(a, "one@example.net", "Disliked", ["Hello"])
    a.wait("Mail not delivered: Disliked", 30)
    check("a message that it does not like", True)
    use(ehlo=["250-x", "250 SIZE 500"])
    write(a, "one@example.net", "Large", ["Hello " * 12] * 10)
    a.wait("Mail not delivered: Large", 30)
    check("one that is too large is not even sent", not server.got and
          server.count("MAIL") == 0, server.commands)

    # The connection breaks at every possible place.
    for place in ("EHLO", "MAIL", "RCPT", "DATA", "END", "RSET", "QUIT"):
        use(drop=place)
        write(a, "one@example.net", "Break at " + place, ["Hello"])
        mail_check(a)
        mail_check(a)
        people = [x[0] for x in server.got]
        # After the end of the data we cannot know, so it may come twice.
        wanted = 2 if place == "END" else 1
        check(f"a break at {place}", len(people) == wanted and "Nothing" in
              a.run("mail queue"), server.commands)

    use(greeting=["220 x"], mail="421 4.3.2 going down")
    write(a, "one@example.net", "Down", ["Hello"])
    s = mail_check(a)
    check("421: another time", "goingdown" in squeeze(s) and not server.got, s)
    a.run("mail cancel 1")
    for greeting in ("554 no service here", "HTTP/1.1 400 Bad Request",
                     "220-never\r\n250 mind", "\0\xff" * 3000):
        use(greeting=[greeting])
        write(a, "one@example.net", "Nonsense", ["Hello"])
        s = mail_check(a)
        check(f"a greeting like {greeting[:14]!r}", "waiting" in s and
              not server.got, s)
        s = a.run("mail cancel 1")
    check("CANCEL takes it out of the queue", "Cancelled" in s and
          "Nothing" in a.run("mail queue"), s)

    options(a, retry=30, giveup=0)
    use(rcpt={"one@example.net": "450 4.2.0 perhaps tomorrow"})
    empty_mailbox(a)
    write(a, "one@example.net", "Hopeless", ["Hello"])
    a.wait("Mail not delivered: Hopeless", 30)
    a.wait_state("READY")
    clear(a)
    s = a.run("mail read 1")
    check("in the end we give up", "give up" in s and
          "perhaps tomorrow" in s and "Nothing" in a.run("mail queue"), s)
    options(a, retry=30, giveup=5, collect=1000, largest=100)

    for to, why in (("x@localhost", "a host without a domain"),
                    ("a..b@example.net", "a name with two periods"),
                    ("x>SIZE=1@example.net", "a trick")):
        s = write(a, to, "x", ["x"])
        check(f"{why} is not an address", "not a proper address" in s or
              "no such user" in s, s)
    sins.extend(server.sins)
    check("never against the rules", not sins, "\n".join(sins))
    server.listener.close()


# ---- Encryption ------------------------------------------------------------

def encryption_tests(a, folder, authority):
    good = f"{folder}/mail.both"
    evil = authority.sign("evil", ["evil.example.com"])
    letters = {"id-1": message("Letter 1"), "id-2": message("Letter 2")}

    def attempt(what, smtp, pop3, insist, works, why=""):
        """Send and collect, and see that it is right or has not begun."""
        out, back = Smtp(**smtp), Pop3(dict(letters), **pop3)
        account(a, smtp=out, pop3=back, encrypt=insist)
        empty_mailbox(a)
        write(a, "one@example.net", "Private", ["Hello"])
        s = squeeze(mail_check(a))
        if works:
            check(what, len(out.got) == 1 and "2new" in s and why in s, s)
        else:
            told = [x for x in out.commands + back.commands if x.split()[0]
                    in ("AUTH", "MAIL", "RCPT", "DATA", "USER", "PASS",
                        "APOP", "STAT", "RETR")]
            check(what, not told and not out.got and s.count(
                squeeze(why)) >= 2, f"{told}\n{s}")
        sins = out.sins + back.sins
        if sins:
            check(what + ": against the rules", False, "\n".join(sins))
        a.run("mail cancel 1")
        out.listener.close()
        back.listener.close()

    methods = {"APOP", "AUTH", "PASS"}
    attempt("upgrade to encryption", {"tls": good, "ehlo": [
        "250-x", "250 AUTH PLAIN"]}, {"tls": good, "methods": {"PASS"}},
            "YES", True, "TLSv1.3")
    attempt("no word to a server that offers no encryption", {},
            {"methods": methods}, "YES", False, "offers no encryption")
    attempt("unless one does not insist", {}, {"methods": methods}, "NO",
            True, "NOTencrypted")
    attempt("no word to one with the wrong certificate", {"tls": evil},
            {"tls": evil, "methods": methods}, "YES", False,
            "another name")
    attempt("whether one insists or not", {"tls": evil},
            {"tls": evil, "methods": methods}, "NO", False, "another name")
    attempt("nothing that was smuggled in before counts",
            {"tls": good, "smuggle": b"250 fine\r\n"},
            {"tls": good, "smuggle": b"+OK\r\n", "methods": methods},
            "YES", False, "before the encryption began")
    attempt("a server that says 454", {"tls": good, "no_tls": True},
            {"methods": methods, "capa": ["USER"]}, "YES", False,
            "offers no encryption")
    account(a)


# ---- POP3, by the book -----------------------------------------------------

def pop3_tests(a):
    server = Pop3()
    sins = []

    def use(messages=(), keep=True, clear_text=False, **how):
        nonlocal server
        sins.extend(server.sins)
        server.listener.close()
        server = Pop3(messages, **how)
        account(a, pop3=server, keep=keep, clear=clear_text)
        empty_mailbox(a)

    three = {f"id-{i}": message(f"Letter {i}", f"Text {i}\r\n")
             for i in (1, 2, 3)}
    use(three)
    s = mail_check(a)
    check("APOP", "OK, 3 new" in s and server.count("PASS") == 0 and
          server.count("DELE") == 0, s)
    server.clear()
    mail_check(a)
    check("what we have is not fetched again", server.count("RETR") == 0)

    use(three, stamp="", methods={"AUTH"})
    s = mail_check(a)
    check("CRAM-MD5", "OK, 3 new" in s, s)
    use(three, stamp="", capa=None, methods={"PASS"})
    s = mail_check(a)
    check("the password is not sent without leave",
          server.count("USER") + server.count("PASS") == 0 and
          "doesnotallow" in squeeze(s), s)
    account(a, pop3=server, clear=True)
    s = mail_check(a)
    check("but with it", "OK, 3 new" in s and server.count("PASS") == 1, s)
    use(three, methods={"PASS"}, clear_text=True)
    s = mail_check(a)
    check("a server whose APOP is not for us", "OK, 3 new" in s, s)
    for stamp in ("<no at sign>", "<nothing>", "<\x01\x02@x>", "<a@b"):
        use(three, stamp=stamp)
        mail_check(a)
        check(f"a time stamp like {stamp!r} is not trusted",
              server.count("APOP") == 0, server.commands)
    use(three, no="-ERR [IN-USE] someone else is reading",
        methods=set(), clear_text=True)
    s = mail_check(a)
    check("a mailbox in use is no reason to send the password",
          server.count("PASS") == 0 and "someoneelse" in squeeze(s), s)

    # Nothing may get lost, and nothing may come twice.
    for place in ("RETR 2", "DELE 2", "QUIT", "LIST", "UIDL"):
        use(dict(three), keep=False, drop=place)
        mail_check(a)
        s = mail_check(a)
        rows = [x for x in mailbox(a).splitlines() if "Letter" in x]
        check(f"a break at {place}", len(rows) == 3 and
              len({x.split("Letter")[1] for x in rows}) == 3 and
              not server.messages, "\n".join(rows) + s)
    use(dict(three), keep=False, half=2)
    mail_check(a)
    check("half a message is not taken for one", mailbox(a).count(
        "Letter") == 1 and len(server.messages) == 3, mailbox(a))
    mail_check(a)
    check("and the rest comes the next time", mailbox(a).count(
        "Letter") == 3 and not server.messages, mailbox(a))

    use(dict(three), refuse={"id-2"})
    s = mail_check(a)
    check("one bad message does not stop the others", mailbox(a).count(
        "Letter") == 2 and "nosuchmessage" in squeeze(s), s)
    # popa3d does this if certain headers are missing.
    use({"same#1": three["id-1"], "other": three["id-2"],
         "same#2": three["id-3"]})
    mail_check(a)
    s = mailbox(a)
    check("different messages with one identifier", "Letter 1" in s and
          "Letter 2" in s and "Letter 3" in s, s)
    server.messages["same#3"] = message("Letter 4")
    s = mail_check(a)
    check("and one more of them later", "OK, 1 new" in s and
          "Letter 4" in s, s)
    use({f"same#{i}": three[f"id-{i}"] for i in (1, 2, 3)}, keep=False,
        drop="RETR 3")
    mail_check(a)
    mail_check(a)
    check("none of them is deleted before we have it", mailbox(a).count(
        "Letter") == 3 and not server.messages, mailbox(a))
    use(dict(three), capa=None, uidl=False)
    s = mail_check(a)
    check("leave them there, but it has no identifiers", "cannottell" in
          squeeze(s) and server.count("RETR") == 0, s)
    account(a, pop3=server, keep=False)
    s = mail_check(a)
    check("otherwise it does not need them", "OK, 3 new" in s and
          not server.messages, s)

    odd = (b"From: BERT\r\nSubject: Odd\r\n\r\n.\r\n..\r\n...x\r\n"
           b"bare\n.\nline ends\r\n" + b"y" * 100000 + b"\r\n"
           b"null \0 and \xff\r\n\r\nlast\r\n")
    use({"odd": odd, "after": three["id-3"]})
    mail_check(a)
    s = mailbox(a)
    check("lines of every kind", "Odd" in s and "Letter 3" in s, s)
    check("nobody outside passes for a user here", "BERT?" in s, s)
    s = a.run("mail read 1")
    check("periods are as they were", "\n.\n..\n...x\nbare\n.\nline ends" in
          s, s[:2000])
    use({"huge": message("Huge", "z" * 70 + "\r\n" * 1 + ("z" * 70 + "\r\n")
                         * 3000), "small": three["id-1"]}, keep=False)
    s = mail_check(a)
    s = mailbox(a)
    check("a message that is too large stays there", "Huge" in s and
          "Letter 1" in s and list(server.messages) == ["huge"] and
          server.count("TOP") == 1 and server.count("RETR") == 1, s)
    use(stat="+OK 999999999 1")
    s = mail_check(a)
    check("a server that lies about how many there are", "toomany" in squeeze(s), s)
    use({"x" * 70: three["id-1"], "y" * 71: three["id-2"]})
    mail_check(a)
    check("identifiers of 70 letters, and 71", mailbox(a).count(
        "Letter") == 1)
    use({f"n{i}": message(f"Flood {i}", sender="=?utf-8?q?=41=0A?= <" +
                          "a" * 500 + "@b>") for i in range(200)})
    s = mail_check(a)
    check("200 messages with a silly sender", "OK, 200 new" in s, s)
    empty_mailbox(a)
    sins.extend(server.sins)
    check("never against the rules", not sins, "\n".join(sins))
    account(a)
    server.listener.close()


def main():
    if os.geteuid() != 0:
        print("--    internet mail tests skipped: they need root")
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
        s = write(a, "x@example.org", "x", ["x"])
        check("without an account", "MAIL SETUP" in s, s)
        clear(a)
        ca = Authority(folder)
        ca.sign("mail", [HOST])
        subprocess.run(f"chmod 644 {folder}/mail.*", shell=True, check=True)
        trust(a, [ca])
        if find("postfix") and find("dovecot"):
            with_real_servers(a, b, folder)
        else:
            print("--    no Postfix and Dovecot here")
        encryption_tests(a, folder, ca)
        smtp_tests(a)
        pop3_tests(a)
        s = a.run("jobs")
        check("and TIMS is well", "ABEND" not in m.log() and "READY" in s, s)
        a.enter("shutdown")
        m.wait_log("TIMS has shut down")
    except (TimeoutError, RuntimeError, OSError, IndexError) as error:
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
