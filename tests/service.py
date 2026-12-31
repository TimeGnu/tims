#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Crash a service on purpose and see that TIMS copes. Uses a disk whose
SPOOL ends with an abend when it is asked to."""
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
    m = Machine("build/crash/tims.fba")
    try:
        a = Terminal(m)
        a.first_user("alice", "correct horse")
        a.type_script("SLOW", ["PARM N", "WAIT &N", "SAY slept &N"])
        a.run("submit slow 8")
        a.key("Clear")
        s = a.run("victim ZSPOOL")
        # E_SERVICE is 14, and VICTIM returns it as its return code.
        check("the caller of a crashing service gets an error",
              "READY (14)" in s, s)
        m.wait_log("Service SPOOL ended, code 200C4000")
        time.sleep(0.5)
        a.key("Clear")
        s = a.run("jobs")
        check("the service starts again by itself", "J00001" in s, s)
        check("and still knows the job that is running",
              s.count("RUNNING") == 1 and
              "interrupted" not in m.log(), s + m.log()[-600:])
        a.wait("Job J00001 ended with return code 0")
        s = a.run("type spool(j00001)")
        check("which ends as if nothing had happened", "slept 8" in s, s)

        # Twice more makes three failures within five minutes.
        a.run("submit slow 12")
        a.run("victim ZSPOOL")
        time.sleep(0.5)
        check("a second failure is forgiven", "not be started again"
              not in m.log(), m.log()[-600:])
        a.run("victim ZSPOOL")
        m.wait_log("It will not be started again")
        check("a third is not", m.log().count("Service SPOOL ended") == 3,
              m.log()[-600:])
        a.key("Clear")
        s = a.run("jobs")
        check("users are told", "that service is not running" in s, s)
        s = a.run("status")
        check("the rest of the system goes on", "J00002" in s, s)
        a.run("restart spool")
        time.sleep(0.5)
        a.key("Clear")
        s = a.run("jobs")
        check("an operator can start it again", "J00002" in s and
              "RUNNING" in s, s)
        a.wait("Job J00002 ended with return code 0")
        check("and even then no job is lost", True)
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
