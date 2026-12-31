#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test several users working at 3270 terminals. Run by "make check"."""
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


def first_user(terminal, name, password):
    terminal.wait("Choose a user name")
    terminal.wait_state("INPUT")
    terminal.enter(name)
    terminal.wait_state("PASSWORD")
    terminal.type(password)
    s = terminal.text()
    check("passwords are not shown", password not in s, s)
    terminal.enter()
    terminal.wait("same again")
    terminal.wait_state("PASSWORD")
    terminal.enter(password)
    terminal.wait_state("READY")
    s = terminal.text()
    check("nor afterwards", password not in s, s)


def main():
    m = Machine("build/tims.fba")
    try:
        a = Terminal(m)
        first_user(a, "alice", "correct horse")
        s = a.run("time")
        check("commands", " UTC" in s and "alice" not in s.split("time")[1]
              .split("\n")[0], s)

        a.enter("type system.help")
        a.wait_state("MORE")
        s = a.text()
        check("a full screen waits", "EXEC SCRIPTS" in s and
              "DATASET NAMES" not in s, s)
        a.enter()
        while a.screen()[21][1:5] == "MORE":
            a.enter()
            time.sleep(0.2)
        a.wait_state("READY")
        s = a.text()
        check("and goes on with Enter", "CANCEL to stop it" in s, s)
        a.key("PF(7)")
        a.wait_state("SCROLLED")
        s = a.text()
        check("PF7 scrolls back", "CANCEL to stop it" not in s and
              "PARM name" in s, s)
        a.enter()
        a.wait_state("READY")
        a.key("PF(1)")
        s = a.wait("add a user")
        check("PF1 gives help", "ADDUSER" in s, s)
        a.run("")
        a.run("say first")
        a.key("PF(12)")
        time.sleep(0.3)
        s = a.screen()[22]
        check("PF12 recalls the last command", s[1:10] == "say first", s)
        a.type(" again")
        a.enter()
        s = a.wait("\nfirst again")
        check("and it can be changed", True)

        a.wait_state("READY")
        a.enter("adduser bob")
        a.wait_state("PASSWORD")
        a.enter("bobs password")
        a.wait("same again")
        a.wait_state("PASSWORD")
        a.enter("bobs password")
        a.wait("User BOB added")

        b = Terminal(m)
        b.logon("bob", "bobs password")
        a.wait_state("READY")
        a.enter("victim L")
        a.wait_state("RUNNING")
        start = time.time()
        for _ in range(5):
            s = b.run("status")
        took = time.time() - start
        check("two users at once", "ALICE" in s and "BOB" in s, s)
        check("a busy program does not hold up the other user "
              f"({took / 5:.2f} s a command)", took < 5)
        s = b.run("type alice.exec")
        check("users are kept apart", "not allowed" in s, s)

        a.enter("say typed ahead")
        time.sleep(0.3)
        a.key("PA(1)")
        s = a.wait("\ntyped ahead")
        check("PA1 stops a program", "VICTIM was cancelled" in s, s)
        check("typing ahead", True)

        c = Terminal(m)
        c.wait("Enter LOGON")
        c.wait_state("INPUT")
        c.enter("logon bob")
        c.wait_state("PASSWORD")
        c.enter("bobs password")
        s = c.wait("already logged on")
        check("one session for each user", True)

        b.close()
        time.sleep(4)
        c.logon("bob", "bobs password")
        check("losing the connection logs off", True)

        a.wait_state("READY")
        a.enter("victim L")
        a.wait_state("RUNNING")
        a.close()
        time.sleep(4)
        s = c.run("status")
        check("even in the middle of a program", "ALICE" not in s, s)

        many = [Terminal(m) for _ in range(7)]
        for t in many:
            t.wait("Enter LOGON")
        check("eight terminals", True)
        for t in many[1:]:
            t.close()

        c.wait_state("READY")
        c.key("PF(3)")
        c.wait("Enter LOGON")
        check("PF3 logs off", True)
        many[0].logon("alice", "correct horse")
        many[0].enter("shutdown")
        m.wait_log("TIMS has shut down")
        check("shutdown with users at terminals", True)
        many[0].close()
        c.close()
    except (TimeoutError, RuntimeError) as error:
        check(str(error).split("\n", maxsplit=1)[0], False, str(error))
        print("\n".join(m.log().splitlines()[-12:]))
    finally:
        m.remove()
    sys.exit(failed)


main()
