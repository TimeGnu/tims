#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test mail between users. Run by "make check"."""
import subprocess
import sys
import time

from tn3270 import Machine, Terminal

failed = 0


def check(what, good, screen=""):
    global failed
    print(("ok    " if good else "FAIL  ") + what)
    if not good:
        failed = 1
        print("\n".join("      " + x for x in screen.splitlines()))


def main():
    m = Machine("build/tims.fba")
    try:
        a = Terminal(m)
        a.first_user("alice", "correct horse")
        a.add_user("bob", "bobs password")
        b = Terminal(m)
        b.logon("bob", "bobs password")

        # Write with the full screen and the editor.
        a.enter("mail bob")
        a.wait("NEW MESSAGE")
        a.type("Lunch on Friday")
        a.enter()
        a.wait("Command ===>")
        a.do("MoveCursor(2,8)")
        a.type("Shall we meet at noon?")
        a.enter()
        time.sleep(0.3)
        a.key("PF(3)")
        a.wait("PF5 sends it")
        a.key("PF(5)")
        s = a.wait("Sent to bob")
        check("send a message", True)
        s = b.wait("Mail from ALICE: Lunch on Friday")
        check("the other user is told at once", True)

        b.wait_state("READY")
        b.enter("mail")
        s = b.wait("MAIL FOR BOB")
        check("it is in the mailbox, and new", "*    1" in s and
              "ALICE" in s and "Lunch on Friday" in s, s)
        b.enter("s")
        s = b.wait("MESSAGE 1")
        check("read it", "From: ALICE" in s and "To: bob" in s and
              "Shall we meet at noon?" in s and "Date: " in s, s)

        # Reply, with the text quoted.
        b.key("PF(5)")
        s = b.wait("NEW MESSAGE")
        check("a reply is addressed", "ALICE" in s and
              "Re: Lunch on Friday" in s, s)
        b.enter()
        s = b.wait("Command ===>")
        check("and quotes the message", "> Shall we meet at noon?" in s, s)
        b.do("MoveCursor(2,1)")
        b.type("i")
        b.enter()
        time.sleep(0.3)
        b.type("Yes!")
        b.enter()
        time.sleep(0.3)
        b.key("PF(3)")
        b.wait("PF5 sends it")
        b.key("PF(5)")
        a.wait("Mail from BOB: Re: Lunch on Friday")
        check("the reply arrives", True)
        time.sleep(0.5)
        b.key("PF(3)")
        s = b.wait("MAIL FOR BOB")
        check("the first message is not new any more", "*    1" not in s
              and "    1  " in s, s)
        b.enter("d")
        s = b.wait("1 deleted")
        check("delete it", "0 messages" in s, s)
        b.key("PF(3)")
        b.wait_state("READY")

        # Line by line, from a script, with a forged sender.
        b.type_script("LINES", ["From: MALLORY", "Date: never",
                                "This text comes from a dataset."])
        b.run("assign input exec(lines)")
        s = b.run("mail send alice Report for today")
        check("send a dataset", "\nSent" in s, s)
        a.wait("Mail from BOB: Report for today")
        a.key("Clear")
        s = a.run("mail read 2")
        check("read line by line", "This text comes" in s and
              "Subject: Report for today" in s, s)
        b.type_script("FORGED", ["To: ALICE", "From: MALLORY",
                                 "Subject: Trust me", "", "Pay at once."])
        a.key("Clear")
        s = b.run("victim Mbob.exec(forged)")
        a.wait("Mail from BOB: Trust me")
        a.wait_state("READY")
        a.key("Clear")
        s = a.run("mail read 3")
        check("nobody can write in another's name", "From: BOB" in s and
              "MALLORY" not in s, s)
        s = b.run("victim Malice.mail.inbox(M00001)")
        check("nor send what they may not read", "you are not allowed" in s
              and "READY (1)" in s, s)
        s = b.run("type alice.mail.inbox(m00001)")
        check("mailboxes are private", "not allowed" in s, s)

        s = b.run("mail send nobody Hello")
        check("unknown users", "NOBODY: there is no such user" in s, s)
        s = b.run("mail send bob@example.org Hello")
        check("other systems must wait", "not possible yet" in s, s)

        # Mail for someone who is not there, and to several at once.
        a.enter("logoff")
        a.wait("Enter LOGON")
        s = b.run("submit mail send alice From a batch job")
        time.sleep(1)
        s = b.run("type spool(j00001)")
        check("send from a batch job", "Sent" in s, s)
        a.logon("alice", "correct horse")
        s = a.text()
        check("new mail is announced at logon", "You have" in s and
              "new message" in s, s)
        b.enter("logoff")
        b.wait("Enter LOGON")
        a.key("Clear")
        s = a.run("list mail.inbox")
        check("and nothing is delivered twice", s.count("00004") == 1 and
              "00005" not in s, s)

        a.enter("shutdown")
        m.wait_log("TIMS has shut down")
        m.stop()
        result = subprocess.run(
            [sys.executable, "tools/mkdisk.py", "check", m.disk],
            capture_output=True, text=True, check=False)
        check("volume is sound", result.returncode == 0, result.stderr)
    except (TimeoutError, RuntimeError) as error:
        check(str(error).split("\n", maxsplit=1)[0], False, str(error))
        print("\n".join(m.log().splitlines()[-12:]))
    finally:
        m.remove()
    sys.exit(failed)


main()
