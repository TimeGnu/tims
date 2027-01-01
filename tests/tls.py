#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test encrypted connections against OpenSSL, good and bad.

Run by "make check". Needs root, openssl and nginx.
"""
import os
import random
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from tn3270 import HOST, INTERFACE, Terminal, network_machine

NAME = "www.example.org"
failed = 0


def check(what, good, screen=""):
    global failed
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print("\n".join("      " + x for x in str(screen).splitlines()))


def find(program):
    return shutil.which(program) or shutil.which(program, path="/usr/sbin")


class Authority:
    """Makes certificates, right and wrong"""

    def __init__(self, folder, name="authority", key="rsa:2048"):
        self.folder, self.name = folder, name
        self.pem = f"{folder}/{name}.pem"
        self.openssl("req", "-x509", *self.key(key), "-nodes", "-keyout",
                     f"{name}.key", "-out", f"{name}.pem", "-days", "30",
                     "-subj", f"/O=Test/CN={name}")

    @staticmethod
    def key(kind):
        if kind.startswith("rsa"):
            return ["-newkey", kind]
        if kind == "ed25519":
            return ["-newkey", kind]
        return ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:" + kind]

    def openssl(self, *args):
        subprocess.run(["openssl", *args], cwd=self.folder, check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def sign(self, name, hosts, key="P-256", dates=None,
             digest="sha256", extra="", chain=""):
        """Returns a file with the certificate and its key."""
        names = ",".join(("IP:" if h[0].isdigit() else "DNS:") + h
                         for h in hosts)
        with open(f"{self.folder}/extra", "w", encoding="utf-8") as f:
            f.write(f"subjectAltName={names}\n{extra}\n" if hosts
                    else extra + "\n")
        self.openssl("req", *self.key(key), "-nodes", "-keyout",
                     f"{name}.key", "-out", f"{name}.csr", "-subj",
                     f"/CN={name}")
        if dates:                       # only "openssl ca" can do this
            with open(f"{self.folder}/index", "w", encoding="utf-8"):
                pass
            with open(f"{self.folder}/ca.cnf", "w", encoding="utf-8") as f:
                f.write("[ca]\ndefault_ca=x\n[x]\ndatabase=index\n"
                        "new_certs_dir=.\nrand_serial=yes\npolicy=p\n"
                        "default_md=sha256\n[p]\ncommonName=supplied\n")
            self.openssl("ca", "-batch", "-config", "ca.cnf", "-in",
                         f"{name}.csr", "-cert", f"{self.name}.pem",
                         "-keyfile", f"{self.name}.key", "-extfile", "extra",
                         "-startdate", dates[0], "-enddate", dates[1],
                         "-notext", "-out", f"{name}.pem")
        else:
            self.openssl("x509", "-req", "-in", f"{name}.csr", "-CA",
                         f"{self.name}.pem", "-CAkey", f"{self.name}.key",
                         "-CAcreateserial", "-extfile", "extra", "-days",
                         "30", "-" + digest, "-out", f"{name}.pem")
        both = f"{self.folder}/{name}.both"
        with open(both, "w", encoding="utf-8") as out:
            for part in (f"{name}.pem", chain, f"{name}.key"):
                if part:
                    with open(f"{self.folder}/{part}",
                              encoding="utf-8") as f:
                        out.write(f.read())
        return both


class Server:
    """Answers every encrypted connection with a small page."""

    def __init__(self, certificate, setup=None, talk=None):
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.set_ciphers("ALL:@SECLEVEL=0")
        self.context.load_cert_chain(certificate)
        if setup:
            setup(self.context)
        self.talk = talk or self.page
        self.names, self.how, self.requests, self.got = [], [], 0, []
        self.context.sni_callback = lambda s, name, c: self.names.append(name)
        self.listener = socket.create_server((HOST, 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                peer, _ = self.listener.accept()
            except OSError:
                return
            peer.settimeout(20)
            try:
                with self.context.wrap_socket(peer, server_side=True) as s:
                    self.how.append((s.version(), s.cipher()[0]))
                    self.requests += 1
                    self.talk(s)
            except (OSError, ValueError):
                pass
            peer.close()

    def page(self, s):
        self.got.append(s.recv(4096))
        s.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 7\r\n\r\nsecret\n")
        s.unwrap()

    def close(self):
        self.listener.close()


def input_dataset(t, name, lines):
    t.wait_state("READY")
    t.enter("input " + name)
    for line in lines + ["."]:
        t.wait_state("INPUT")
        t.enter(line)
        time.sleep(0.03)
    t.wait_state("READY")


def trust(t, authorities):
    """Have an operator trust some more."""
    lines = []
    for a in authorities:
        with open(a.pem, encoding="ascii") as f:
            lines += f.read().split("\n")[:-1]
    input_dataset(t, "system.trust.local", lines)


def fetch(t, rest, seconds=30):
    t.wait_state("READY")
    t.key("Clear")
    t.wait_state("READY")
    t.enter("fetch " + rest)
    time.sleep(0.2)
    end = time.time() + seconds
    while not t.screen()[21][1:].startswith("READY"):
        if time.time() > end:
            raise TimeoutError("FETCH never ended\n" + t.text())
        time.sleep(0.02)
    return " ".join(t.text().split())


def main():
    if os.geteuid() != 0 or not find("openssl") or not find("dnsmasq"):
        print("--    TLS tests skipped: they need root, openssl and dnsmasq")
        return
    folder = tempfile.mkdtemp()
    os.chmod(folder, 0o755)
    m = names = None
    try:
        m = network_machine(folder, nameserver=HOST)
        names = subprocess.Popen(
            [find("dnsmasq"), "-k", "-C", "/dev/null", "-R", "-h",
             "--bind-interfaces", "-a", HOST, "-I", "lo",
             f"--address=/example.org/{HOST}"], stderr=subprocess.DEVNULL)
        ca = Authority(folder)
        ec = Authority(folder, "elliptic", "P-384")
        stranger = Authority(folder, "stranger")
        t = Terminal(m)
        t.first_user("alice", "correct horse")

        t.enter("certtest")
        r = t.wait("CERTTEST:", 60)
        check("the signatures of all whom we trust: " +
              r.split("CERTTEST: ")[1].split("\n")[0], " 0 bad" in r, r)
        t.key("Clear")
        good = ca.sign("good", [NAME])
        s = Server(good)
        r = fetch(t, f"https://{NAME}:{s.port}/ page text")
        check("nobody is trusted without a reason",
              "someone we do not trust" in r and s.requests == 0, r)
        trust(t, [ca, ec])
        start = time.time()
        r = fetch(t, f"https://{NAME}:{s.port}/ page text")
        check(f"a good certificate, in {time.time() - start:.1f} s",
              "7 bytes written" in r, r)
        check("by TLS 1.3, and with the name", s.names[-1:] == [NAME] and
              s.how and s.how[-1][0] == "TLSv1.3", (s.how, s.names))
        s.close()

        # Everything that must work
        def version(v):
            def setup(c):
                c.minimum_version = c.maximum_version = v
            return setup

        two = ssl.TLSVersion.TLSv1_2

        def cipher(name):
            def setup(c):
                version(two)(c)
                c.set_ciphers(name)
            return setup

        def suite(name):
            def setup(c):
                c.num_tickets = 0
                if hasattr(c, "set_ciphersuites"):
                    c.set_ciphersuites(name)
            return setup

        ca.sign("between", [], key="rsa:3072",
                extra="basicConstraints=critical,CA:TRUE")
        between = object.__new__(Authority)
        between.folder, between.name = folder, "between"
        for what, certificate, setup in (
                ("RSA of 4096 bits", ca.sign("rsa4096", [NAME], "rsa:4096"),
                 None),
                ("P-384", ec.sign("p384", [NAME], "P-384", digest="sha384"),
                 None),
                ("P-521", ec.sign("p521", [NAME], "P-521", digest="sha512"),
                 None),
                ("a certificate in between", between.sign(
                    "chained", [NAME], chain="between.pem"), None),
                ("a certificate for *.example.org", ca.sign(
                    "star", ["*.example.org"]), None),
                ("TLS 1.2 with RSA", ca.sign("rsa2048", [NAME], "rsa:2048"),
                 version(two)),
                ("TLS 1.2 with AES-256", good,
                 cipher("ECDHE-ECDSA-AES256-GCM-SHA384")),
                ("TLS 1.2 with ChaCha20", good,
                 cipher("ECDHE-ECDSA-CHACHA20-POLY1305")),
                ("tickets, which we do not use", good,
                 lambda c: setattr(c, "num_tickets", 5))):
            s = Server(certificate, setup)
            r = fetch(t, f"https://{NAME}:{s.port}/ page text")
            check(f"{what}: {s.how[-1][1] if s.how else '?'}",
                  "7 bytes written" in r, r)
            s.close()

        # Everything that must not
        past = ("20200101000000Z", "20210101000000Z")
        future = ("20400101000000Z", "20410101000000Z")
        ca.sign("nobody", ["nobody.example.org"])
        nobody = object.__new__(Authority)
        nobody.folder, nobody.name = folder, "nobody"
        for what, certificate, setup, why in (
                ("another name", ca.sign("other", ["evil.example.com"]),
                 None, "is for another name"),
                ("a name that only looks right", ca.sign(
                    "like", ["www.example.org.evil.com", "example.org",
                             "*.www.example.org", "xwww.example.org"]), None,
                 "is for another name"),
                ("someone unknown", stranger.sign("odd", [NAME]), None,
                 "someone we do not trust"),
                ("itself", stranger.sign("self", [NAME]), None,
                 "someone we do not trust"),
                ("a server that is no authority", nobody.sign(
                    "forged", [NAME], chain="nobody.pem"), None,
                 "someone we do not trust"),
                ("SHA-1", ca.sign("sha1", [NAME], digest="sha1"), None, ""),
                ("RSA of 1024 bits", ca.sign("weak", [NAME], "rsa:1024"),
                 None, ""),
                ("TLS 1.1", good, version(ssl.TLSVersion.TLSv1_1), ""),
                ("keys that can be found out later", ca.sign(
                    "static", [NAME], "rsa:2048"), cipher("AES256-GCM-SHA384"),
                 ""),
                ("CBC", good, cipher("ECDHE-ECDSA-AES256-SHA384"), "")):
            s = Server(certificate, setup)
            r = fetch(t, f"https://{NAME}:{s.port}/ none text")
            check(f"not with {what}", "bytes written" not in r and why in r
                  and not s.got, (r, s.got))
            s.close()
        for what, dates, why in (("yesterday", past, "has expired"),
                                 ("tomorrow", future, "not valid yet")):
            s = Server(ca.sign(what, [NAME], dates=dates))
            r = fetch(t, f"https://{NAME}:{s.port}/ none text")
            check(f"not with one from {what}", why in r, r)
            s.close()

        # Without a word at the end, a file may have been cut off.
        def unsaid(s):
            s.recv(4096)
            s.sendall(b"HTTP/1.1 200 OK\r\n\r\nhalf of it\n")
            os.close(s.detach())

        def said(s):
            s.recv(4096)
            s.sendall(b"HTTP/1.1 200 OK\r\n\r\nall of it\n")
            s.unwrap()

        for talk, good_end in ((said, True), (unsaid, False)):
            s = Server(good, talk=talk)
            r = fetch(t, f"https://{NAME}:{s.port}/ page text")
            check("an end that is announced" if good_end else
                  "and one that is not", ("bytes written" in r) == good_end
                  and good_end == ("not complete" not in r), r)
            s.close()

        def down(s):
            s.recv(4096)
            s.sendall(b"HTTP/1.1 302 Found\r\nLocation: http://" +
                      NAME.encode() + b"/x\r\nContent-Length: 0\r\n\r\n")
            s.unwrap()

        s = Server(good, talk=down)
        r = fetch(t, f"https://{NAME}:{s.port}/ none text")
        check("nobody sends us to where it is not encrypted",
              "without encryption" in r, r)
        s.close()

        # What does not speak TLS at all
        for what, data in (("HTTP", b"HTTP/1.1 400 Bad Request\r\n\r\n"),
                           ("silence", None), ("noise", os.urandom(70000))):
            listener = socket.create_server((HOST, 0))

            def answer(listener=listener, data=data):
                peer, _ = listener.accept()
                peer.recv(4096)
                if data:
                    peer.sendall(data)
                peer.close()

            threading.Thread(target=answer, daemon=True).start()
            r = fetch(t, f"https://{NAME}:{listener.getsockname()[1]}/ none")
            check(f"a server that answers with {what}", "READY (8)" in r, r)
            listener.close()

        # CONNECT talks both ways.
        def echo(s):
            while True:
                data = s.recv(4096)
                if not data:
                    return
                s.sendall(b"<" + data.strip() + b">\r\n")

        s = Server(good, talk=echo)
        t.key("Clear")
        t.wait_state("READY")
        t.enter(f"connect {NAME} {s.port} tls")
        t.wait("Encrypted with TLSv1.3")
        t.enter("hello")
        t.wait("<hello>")
        t.enter("again")
        r = t.wait("<again>")
        check("CONNECT with TLS", True)
        t.enter(".")
        s.close()

        # A file that is large enough to notice a mistake
        if find("nginx"):
            big = random.Random(5).randbytes(5_000_000)
            os.mkdir(f"{folder}/www")
            with open(f"{folder}/www/big", "wb") as f:
                f.write(big)
            with open(f"{folder}/nginx.conf", "w", encoding="utf-8") as f:
                f.write(f"""
pid {folder}/pid; error_log {folder}/error.log;
events {{ }}
http {{
  access_log off; client_body_temp_path {folder}/t1;
  proxy_temp_path {folder}/t2; fastcgi_temp_path {folder}/t3;
  uwsgi_temp_path {folder}/t4; scgi_temp_path {folder}/t5;
  server {{
    listen {HOST}:8443 ssl; root {folder}/www;
    ssl_certificate {folder}/good.pem; ssl_certificate_key {folder}/good.key;
  }}
}}
""")
            web = subprocess.Popen([find("nginx"), "-c",
                                    f"{folder}/nginx.conf", "-g",
                                    "daemon off;"])
            time.sleep(1)
            r = fetch(t, f"https://{NAME}:8443/big big", 180)
            web.terminate()
            check("5 MB: " + r.split("ALICE.BIG, ")[-1][:10],
                  "5000000 bytes written" in r, r)
            t.key("Clear")
            t.enter("shutdown")
            m.wait_log("TIMS has shut down")
            m.stop()
            stored = subprocess.run(
                [sys.executable, "tools/mkdisk.py", "get", m.disk,
                 "ALICE.BIG"], capture_output=True, check=True).stdout
            check("every byte of it is right", stored == big)
    except (TimeoutError, RuntimeError, OSError,
            subprocess.CalledProcessError) as error:
        check(str(error).split("\n", maxsplit=1)[0], False, str(error))
    finally:
        if names:
            names.terminate()
        if m:
            m.remove()
        subprocess.run(["ip", "link", "del", INTERFACE], check=False,
                       stderr=subprocess.DEVNULL)
        shutil.rmtree(folder, ignore_errors=True)
    sys.exit(failed)


if __name__ == "__main__":
    main()
