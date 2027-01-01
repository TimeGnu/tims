#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test how we read and write internet messages, on the host.

Run by "make check". Uses the examples in the RFCs, Python's own email
library as a second opinion, and a great deal of nonsense.
"""
import base64
import email
import email.header
import email.message
import email.policy
import hashlib
import hmac
import quopri
import random
import re
import struct
import subprocess
import sys

failed = 0
child = None


def ask(what, data):
    if isinstance(data, str):
        data = data.encode()
    child.stdin.write(what.encode() + struct.pack("<I", len(data)) + data)
    child.stdin.flush()
    head = child.stdout.read(4)
    if len(head) < 4:
        raise RuntimeError(f"it crashed at {what} {data[:300]!r}")
    return child.stdout.read(struct.unpack("<I", head)[0])


def check(what, got, wanted=True):
    global failed
    good = got == wanted
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print(f"      got    {got!r}\n      wanted {wanted!r}")


def decoded(text):
    return ask("d", text).decode("latin-1")


def digests():
    check("MD5: RFC 1321", [ask("m", x).decode() for x in (
        "", "a", "abc", "message digest", "1234567890" * 8)], [
        "d41d8cd98f00b204e9800998ecf8427e", "0cc175b9c0f1b6a831c399e269772661",
        "900150983cd24fb0d6963f7d28e17f72", "f96b697d7cb7938d525a2f31aaf161d0",
        "57edf4a22be3c955ac49da2e2107b67a"])
    check("APOP: the example in RFC 1939", ask(
        "m", "<1896.697170952@dbc.mtview.ca.us>tanstaaf"),
        b"c4c9334bac560ecc979e58001b3e22fb")
    check("CRAM-MD5: the example in RFC 2195", ask(
        "h", "tanstaaftanstaaf\0<1896.697170952@postoffice.reston.mci.net>"),
        b"b913a602c7eda7a495b4e6e7334d3890")
    good = True
    for n in range(300):
        data = random.randbytes(n)
        key = bytes(random.randrange(1, 256) for _ in range(n // 2))
        good &= ask("m", data).decode() == hashlib.md5(data).hexdigest()
        good &= (ask("h", key + b"\0" + data).decode() ==
                 hmac.new(key, data, "md5").hexdigest())
        good &= ask("b", data) == base64.b64encode(data)
        good &= ask("B", base64.encodebytes(data)) == data
    check("digests and Base64 of every length up to 300", good)


def headers():
    # RFC 2047, section 8
    for raw, wanted in (
            ("=?US-ASCII?Q?Keith_Moore?= <moore@cs.utk.edu>",
             "Keith Moore <moore@cs.utk.edu>"),
            ("=?ISO-8859-1?Q?Keld_J=F8rn_Simonsen?= <keld@dkuug.dk>",
             "Keld Jørn Simonsen <keld@dkuug.dk>"),
            ("=?ISO-8859-1?B?SWYgeW91IGNhbiByZWFkIHRoaXMgeW8=?= "
             "=?ISO-8859-2?B?dSB1bmRlcnN0YW5kIHRoZSBleGFtcGxlLg==?=",
             "If you can read this you understand the example."),
            ("(=?ISO-8859-1?Q?a?=)", "(a)"),
            ("(=?ISO-8859-1?Q?a?= b)", "(a b)"),
            ("(=?ISO-8859-1?Q?a?=     =?ISO-8859-1?Q?b?=)", "(ab)"),
            ("(=?ISO-8859-1?Q?a_b?=)", "(a b)"),
            ("(=?ISO-8859-1?Q?a?= =?ISO-8859-2?Q?_b?=)", "(a b)"),
            ("=?utf-8*de?q?Gr=C3=BC=C3=9Fe?=", "Grüße"),
            ("a =?broken ?= b =?x?y?z?=", "a =?broken ?= b =?x?y?z?="),
            ("=?utf-8?q?line=0Abreak?=", "line break"),
            ("bell\x07 and \x1b[2J escape", "bell and [2J escape")):
        check("decode " + repr(raw[:50]), decoded(raw), wanted)

    random.seed(3)
    good = True
    for _ in range(3000):
        text = "".join(random.choice(
            ["a", "b", " ", "word", "é", "ü", "€", "😀", "=", "?", "_",
             "long" * 5, ",", '"', "=?"]) for _ in range(random.randrange(40)))
        lines = ask("e", text).decode("ascii")
        good &= lines.endswith("\n") and all(
            len(x) <= 78 and x.strip() for x in lines[:-1].split("\n"))
        good &= all(x.startswith(" ") for x in lines[:-1].split("\n")[1:])
        good &= all(len(w) <= 75 for w in lines.split() if "=?UTF" in w)
        back = str(email.header.make_header(email.header.decode_header(
            lines[9:-1].replace("\n", ""))))
        if back.strip() != text.strip():
            good = False
            print(repr(text), repr(lines), repr(back))
            break
    check("3000 subjects, as Python reads them", good)


def addresses():
    def parse(text):
        return [tuple(x.split("|")) for x in
                ask("a", text).decode().splitlines()]

    # RFC 5322, appendix A
    for raw, wanted in (
            ("John Doe <jdoe@machine.example>",
             [("John Doe", "jdoe@machine.example", "", "1")]),
            ('"Joe Q. Public" <john.q.public@example.com>',
             [("Joe Q. Public", "john.q.public@example.com", "", "1")]),
            ('Mary Smith <mary@x.test>, jdoe@example.org, Who? <one@y.test>',
             [("Mary Smith", "mary@x.test", "", "1"),
              ("", "jdoe@example.org", "jdoe@example.org", "1"),
              ("Who?", "one@y.test", "", "1")]),
            ('<boss@nil.test>, "Giant; \\"Big\\" Box" <sysservices@example.net>',
             [("", "boss@nil.test", "", "1"),
              ('Giant; "Big" Box', "sysservices@example.net", "", "1")]),
            ("A Group:Ed Jones <c@a.test>,joe@where.test,John "
             "<jdoe@one.test>;",
             [("Ed Jones", "c@a.test", "", "1"),
              ("", "joe@where.test", "joe@where.test", "1"),
              ("John", "jdoe@one.test", "", "1")]),
            ("Undisclosed recipients:;", [("", "", "", "0")]),
            ("Pete(A nice \\) chap) <pete(his account)@silly.test(his host)>",
             [("Pete", "pete@silly.test", "", "1")]),
            ("Joe Q. Public <john.q.public@example.com>",
             [("Joe Q. Public", "john.q.public@example.com", "", "1")]),
            ("Mary Smith <@node.test:mary@example.net>, , "
             "jdoe@test  . example",
             [("Mary Smith", "mary@example.net", "", "1"),
              ("", "jdoe@test.example", "jdoe@test . example", "1")]),
            ("me@[IPv6:2001:db8::1], alice BOB",
             [("", "me@[IPv6:2001:db8::1]", "", "1"),
              ("", "aliceBOB", "alice BOB", "0")])):
        got = parse(raw)
        if "IPv6" in raw:
            got[0] = (got[0][0], got[0][1], "", got[0][3])
        check("addresses " + repr(raw[:44]), got, wanted)
    for a, wanted in {
            "a@b.c": 1, "a@b": 0, "a@@b.c": 0, ".a@b.c": 0, "a.@b.c": 0,
            "a..b@c.d": 0, "@b.c": 0, "a@-b.c": 0, "a@b-.c": 0, "a@b..c": 0,
            "a@b.c.": 0, "x" * 64 + "@b.c": 1, "x" * 65 + "@b.c": 0,
            "a@" + "b" * 63 + ".c": 1, "a@" + "b" * 64 + ".c": 0,
            '"a b"@c.d': 1, "a+b=c/d!#$%&'*?^_`{}~@c.d": 1,
            "é@b.c": 0, "a@[192.0.2.1]": 1, "a@[]": 0, "a": 0}.items():
        check(f"is {a[:30]} an address", parse(a)[0][3], str(wanted))
    for raw, wanted in (("Alice Example", "Alice Example"),
                        ("J. Q. Public", '"J. Q. Public"'),
                        ('a "b" \\', '"a \\"b\\" \\\\"'),
                        ("Zoë", "=?UTF-8?Q?Zo=C3=AB?=")):
        check("write the name " + raw, ask("p", raw).decode(), wanted)


def parts_of(data):
    return [(m[1].decode(), m[2].decode("latin-1"), m[3] == b"1", m[4])
            for m in split_answer(ask("s", data))]


def split_answer(answer):
    at = 0
    while at < len(answer):
        m = re.compile(rb"\{([^|]*)\|([^|]*)\|(\d)\|(\d+)\}").match(answer, at)
        n = int(m[4])
        yield (None, m[1], m[2], m[3], answer[m.end():m.end() + n])
        at = m.end() + n


def parts():
    # RFC 2046, section 5.1.1
    got = parts_of(
        "MIME-Version: 1.0\nContent-type: multipart/mixed; "
        'boundary="simple boundary"\n\nThis is the preamble.\n'
        "\n--simple boundary\n\nThis is implicitly typed plain.\n"
        "It does NOT end with a linebreak.\n--simple boundary\n"
        "Content-type: text/plain; charset=us-ascii\n\nThis is explicit.\n"
        "It DOES end with a linebreak.\n\n--simple boundary--\n\nepilogue\n")
    check("the example in RFC 2046", got, [
        ("text/plain", "", False, b"This is implicitly typed plain.\n"
         b"It does NOT end with a linebreak."),
        ("text/plain", "", False, b"This is explicit.\n"
         b"It DOES end with a linebreak.\n")])

    m = email.message.EmailMessage()
    m["Subject"] = "x"
    m.set_content("Plain grüße\n")
    m.add_alternative("<p>Fancy</p>", subtype="html")
    pdf = random.randbytes(5000)
    m.add_attachment(pdf, maintype="application", subtype="pdf",
                     filename="Käse und Brot.pdf")
    m.add_attachment("text, attached\n", filename="notes.txt")
    data = m.as_bytes()
    check("a message from Python, with attachments", parts_of(data), [
        ("text/plain", "", False, "Plain grüße\n".encode("latin-1")),
        ("application/pdf", "Käse und Brot.pdf", True, pdf),
        ("text/plain", "notes.txt", True, b"text, attached\n")])
    cut = data[:data.index(b"Fancy") + 2]
    check("the same, cut off", parts_of(cut)[0][3],
          "Plain grüße\n".encode("latin-1"))
    got = parts_of(
        "Content-Type: text/html; charset=utf-8\n\n<html><head><title>T"
        "</title><style>p {x}</style></head><body><h1>Hello</h1><p>One "
        "&amp; <b>two</b>&nbsp;&lt;3 &#233; &hellip;<br>three<ul><li>a<li>b"
        '</ul><a href="http://evil.example/">My bank</a><script>x()</script>'
        "<!-- no --> end")[0][3].decode("latin-1")
    check("HTML", got, "Hello\n\nOne & two <3 é ...\nthree\n* a\n* b\n"
          "[http://evil.example/] My bank end")
    check("Windows quotes", parts_of(
        b"Content-Type: text/plain; charset=windows-1252\n\n"
        b"\x93Hi\x94 \x80 5 \x85")[0][3], b'"Hi" EUR 5 ...')
    check("an unknown encoding", parts_of(
        "Content-Type: text/plain\nContent-Transfer-Encoding: x-odd\n\nx")
        [0][0], "application/octet-stream")
    deep = "".join(f"Content-Type: multipart/mixed; boundary=b{i}\n\n--b{i}\n"
                   for i in range(100)) + "\ntext"
    check("parts in parts in parts", len(parts_of(deep)) <= 1)

    good = True
    for _ in range(3000):
        line = "".join(random.choice(
            ["a", " ", "\t", "=", "é", "\x01", "word ", "."])
            for _ in range(random.randrange(200))).encode()
        q = ask("q", line)
        good &= all(len(x) <= 76 and not x.endswith((b" ", b"\t"))
                    for x in q.split(b"\n"))
        good &= quopri.decodestring(q) == line + b"\n"
        good &= max(q) < 127
        good &= parts_of(b"Content-Type: application/x\nContent-Transfer-"
                         b"Encoding: quoted-printable\n\n" + q)[0][3] == \
            line + b"\n"
    check("3000 quoted-printable lines, as Python reads them", good)


def nonsense():
    random.seed(11)
    words = [b"Content-Type: ", b"multipart/mixed", b"multipart/alternative",
             b"; boundary=", b"b", b'"', b"--b", b"--b--", b"\n", b"\n\n",
             b"\r\n", b"text/html", b"text/plain", b"charset=", b"utf-8",
             b"iso-8859-1", b"Content-Transfer-Encoding: ", b"base64",
             b"quoted-printable", b"=?", b"?=", b"?Q?", b"?B?", b"=", b"=3",
             b"<", b">", b"<a href=", b"<script>", b"<!--", b"&", b"&#x",
             b";", b"(", b")", b"\\", b"@", b",", b":", b" ", b"\t", b"\0",
             b"\xff", b"\xe2\x82", b"Content-Disposition: attachment",
             b"filename*=", b"utf-8''%", b"[", b"]", b"x" * 300]
    for _ in range(60000):
        data = b"".join(random.choice(words)
                        for _ in range(random.randrange(40)))
        ask(random.choice("depfqassss"), data)
    check("60000 pieces of nonsense do no harm", child.poll() is None)


def main():
    global child
    child = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE)
    for test in (digests, headers, addresses, parts, nonsense):
        try:
            test()
        except (RuntimeError, BrokenPipeError) as error:
            check(f"{test.__name__}: {error}", False)
            break
    child.stdin.close()
    sys.exit(failed or child.wait())


if __name__ == "__main__":
    main()
