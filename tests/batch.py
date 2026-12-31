#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Test the editor, batch jobs and printing. Run by "make check"."""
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


class Editor:
    """EDIT on a terminal; lines count from 1 at the top of the screen."""

    def __init__(self, terminal, name):
        self.t = terminal
        terminal.wait_state("READY")
        terminal.enter("edit " + name)
        terminal.wait("Command ===>")
        time.sleep(0.2)

    def at(self, line, column, text):
        self.t.do(f"MoveCursor({line + 1},{column})")
        self.t.type(text)

    def prefix(self, line, text):
        self.at(line, 1, text)

    def text(self, line, text):
        self.at(line, 8, text)

    def command(self, text):
        self.t.do("MoveCursor(1,14)")
        self.t.do("EraseEOF()")
        self.t.enter(text)
        time.sleep(0.3)

    def enter(self):
        self.t.enter()
        time.sleep(0.3)

    def lines(self):
        found = []
        for row in self.t.screen()[2:23]:
            if row[1:7].isdigit():
                found.append(row[8:].rstrip())
        return found

    def leave(self, key="PF(3)"):
        self.t.key(key)
        self.t.wait_state("READY")


def edit(a):
    e = Editor(a, "poem")
    e.prefix(1, "i5")
    e.enter()
    for i, word in enumerate(("one", "two", "three", "four", "five"), 1):
        e.text(i, word)
    e.enter()
    check("typing on several lines", e.lines() ==
          ["one", "two", "three", "four", "five", ""], str(e.lines()))
    e.prefix(6, "d")
    e.prefix(1, "c")
    e.prefix(3, "a")
    e.enter()
    check("delete and copy together", e.lines() ==
          ["one", "two", "three", "one", "four", "five"], str(e.lines()))
    e.prefix(1, "mm")
    e.enter()
    e.prefix(2, "mm")
    e.prefix(6, "a")
    e.enter()
    check("move a group", e.lines() ==
          ["three", "one", "four", "five", "one", "two"], str(e.lines()))
    e.prefix(5, "r10")
    e.enter()
    check("repeat ten times", e.lines().count("one") == 12, str(e.lines()))
    e.prefix(6, "d10 ")
    e.text(1, "THREE x THREE")
    e.enter()
    check("delete ten, and change text at the same time", e.lines() ==
          ["THREE x THREE", "one", "four", "five", "one", "two"],
          str(e.lines()))
    e.command("change one 'number 1' all")
    s = a.text()
    check("CHANGE ... ALL", e.lines()[1] == "number 1" and "2 changes" in s, s)
    e.command("change three 3")
    check("CHANGE one", e.lines()[0] == "3 x THREE", str(e.lines()))
    e.command("find FIVE")
    row = int(a.do("Query(Cursor)")[0].split()[0])
    check("FIND puts the cursor there", row == 5, str(row))
    e.text(2, "    indented")
    e.enter()
    check("typing over", e.lines()[1] == "    indented", str(e.lines()))
    e.command("save")
    e.text(1, "unwanted")
    e.command("quit")
    a.wait_state("READY")
    s = a.run("type poem")
    check("QUIT keeps what was saved", "unwanted" not in s and
          "\n    indented\n" in s, s)

    # A line wider than the screen
    e = Editor(a, "wide")
    e.text(1, "a" * 72)
    e.t.key("PF(11)")
    time.sleep(0.3)
    e.at(1, 8 + 36, "b" * 30)
    e.t.key("PF(10)")
    time.sleep(0.3)
    e.leave()
    s = a.run("copy wide wider")
    s = a.run("list wide")
    check("editing beyond column 72", " 104 " in s, s)

    # A job saves the same dataset while we edit it.
    a.type_script("LATER", ["WAIT 3", "COPY WIDE POEM"])
    a.run("submit later")
    e = Editor(a, "poem")
    e.text(1, "mine")
    e.enter()
    time.sleep(4)
    e.command("save")
    s = a.text()
    check("a change by someone else is noticed", "Someone else" in s, s)
    e.command("quit")
    a.wait_state("READY")
    s = a.run("type spool(j00001)")
    check("output of a batch job", "Job J00001 of ALICE started" in s and
          "with return code 0" in s, s)


def batch(m, a):
    a.type_script("SLOW", ["PARM N", "SAY job &N begins", "WAIT &N",
                           "SAY job &N ends"])
    for _ in range(4):
        a.run("submit slow 6")
    a.key("Clear")
    s = a.run("jobs")
    check("three jobs run and the fourth waits", s.count("RUNNING") == 3 and
          s.count("WAITING") == 1, s)
    a.run("cancel j00005")
    a.run("cancel 4")
    s = a.wait("J00004 was cancelled")
    check("cancel a waiting job and a running one", True)
    a.key("Clear")
    s = a.run("jobs")
    check("the others go on", s.count("RUNNING") == 2 and
          "WAITING" not in s, s)
    a.wait("Job J00002 ended with return code 0")
    s = a.run("type spool(j00002)")
    check("their output is complete", "job 6 begins" in s and
          "job 6 ends" in s, s)

    a.run("submit slow 3")
    a.enter("logoff")
    a.logon("alice", "correct horse")
    time.sleep(3.5)
    s = a.run("type spool(j00006)")
    check("a job outlives its user's session", "job 3 ends" in s, s)

    a.run("submit victim S0")
    s = a.wait("J00007")
    a.wait("ended with return code 12")
    check("a failing job reports its return code", True)

    a.run("print system.help")
    time.sleep(2)
    with open(m.printer, encoding="latin-1") as f:
        printed = [line.rstrip() for line in f.read().splitlines()]
    with open("system/help.txt", encoding="utf-8") as f:
        wanted = [line.rstrip() for line in f.read().splitlines()]
    at = next((i for i, line in enumerate(printed)
               if "SYSTEM.HELP" in line), -2) + 2
    check("printing", printed[at:at + len(wanted)] == wanted,
          "\n".join(printed[:20]))

    a.run("restart spool")
    m.wait_log("Service SPOOL ended")
    time.sleep(0.5)
    a.key("Clear")
    s = a.run("jobs")
    check("a service can be restarted", "There are no jobs" in s, s)

    # Pull the plug with jobs running and waiting.
    for _ in range(4):
        a.run("submit slow 5")
    m.process.kill()
    m.process.wait()
    a.close()
    m.start()
    m.wait_log("was interrupted")
    time.sleep(1)
    check("interrupted jobs are reported", m.log().count("was interrupted")
          == 3, m.log())
    a = Terminal(m)
    a.logon("alice", "correct horse")
    a.wait_state("READY")
    s = a.run("jobs")
    check("waiting jobs survive a crash", "J00012" in s and
          s.count("RUNNING") == 1, s)
    s = a.run("submit time")
    check("and numbers go on", "J00013" in s, s)
    a.close()


def main():
    m = Machine("build/tims.fba")
    try:
        a = Terminal(m)
        a.wait("Choose a user name")
        a.wait_state("INPUT")
        a.enter("alice")
        for text in ("New password", "same again"):
            a.wait(text)
            a.wait_state("PASSWORD")
            a.enter("correct horse")
        a.wait_state("READY")
        edit(a)
        batch(m, a)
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
