#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Drive TIMS in Hercules through real 3270 terminals, for tests.

Uses s3270, the scriptable terminal from the x3270 family.
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERCULES = os.environ.get("HERCULES", "hercules")
INTERFACE = "timstest"      # for the network tests
TIMS, HOST = "192.168.200.2", "192.168.200.1"


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Machine:
    """A running Hercules with a copy of a TIMS disk."""

    def __init__(self, disk, network=None):
        """With network, the addresses of TIMS and of this end."""
        self.network = network
        if network:         # as README.md says
            subprocess.run(["ip", "link", "del", INTERFACE],
                           stderr=subprocess.DEVNULL, check=False)
            for command in (
                    ["tuntap", "add", "dev", INTERFACE, "mode", "tun"],
                    ["addr", "add", network[1], "peer", network[0], "dev",
                     INTERFACE],
                    ["link", "set", INTERFACE, "up"]):
                subprocess.run(["ip"] + command, check=True)
        self.directory = tempfile.mkdtemp()
        self.disk = os.path.join(self.directory, "disk.fba")
        shutil.copy(disk, self.disk)
        self.start()

    def start(self):
        self.port = free_port()
        with open("conf/tims.cnf", encoding="utf-8") as f:
            text = f.read()
        text = text.replace("disk/tims.fba", self.disk)
        self.printer = os.path.join(self.directory, "printer.txt")
        text = text.replace("disk/printer.txt", self.printer)
        text = re.sub(r"(?m)^CNSLPORT.*$", f"CNSLPORT {self.port}", text)
        if self.network:
            text += f"\n0E20.2 CTCI {INTERFACE}\n"
        config = os.path.join(self.directory, "tims.cnf")
        with open(config, "w", encoding="utf-8") as f:
            f.write(text)
        self.logname = os.path.join(self.directory, "log")
        if os.path.exists(self.logname):
            os.remove(self.logname)
        self.process = subprocess.Popen(
            [HERCULES, "-f", config, "-o", self.logname],
            stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL, text=True)
        self.command("ipl 0200")
        self.wait_log("TIMS is ready")

    def command(self, text):
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()

    def log(self):
        try:
            with open(self.logname, encoding="utf-8", errors="replace") as f:
                return f.read()
        except FileNotFoundError:
            return ""

    def wait_log(self, text, seconds=20):
        end = time.time() + seconds
        while text not in self.log():
            if time.time() > end:
                raise TimeoutError(f"log never said: {text}\n" +
                                   "\n".join(self.log().splitlines()[-15:]))
            time.sleep(0.05)

    def stop(self):
        if self.process.poll() is not None:
            return
        try:
            self.command("quit")
            self.process.wait(10)
        except (OSError, subprocess.TimeoutExpired):
            self.process.kill()
            self.process.wait()

    def remove(self):
        self.stop()
        shutil.rmtree(self.directory, ignore_errors=True)


def network_machine(folder, nameserver=None):
    """A machine on the test link, with its own configuration."""
    disk = os.path.join(folder, "disk.fba")
    config = os.path.join(folder, "network.txt")
    shutil.copy("build/tims.fba", disk)
    with open(config, "w", encoding="utf-8") as f:
        f.write(f"ADDRESS {TIMS}\nGATEWAY {HOST}\n")
        if nameserver:
            f.write(f"NAMESERVER {nameserver}\n")
    subprocess.run([sys.executable, "tools/mkdisk.py", "build", disk,
                    "build/supervisor.bin", "--text",
                    "SYSTEM.NETWORK=" + config], check=True,
                   stdout=subprocess.DEVNULL)
    return Machine(disk, network=(TIMS, HOST))


class Terminal:
    """One 3270 with 24 lines of 80."""

    def __init__(self, machine):
        self.process = subprocess.Popen(
            ["s3270", "-model", "3278-2", "-utf8"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.do(f"Connect(127.0.0.1:{machine.port})")
        self.do("Wait(5,InputField)")

    def do(self, action):
        self.process.stdin.write(action + "\n")
        self.process.stdin.flush()
        data = []
        while True:
            line = self.process.stdout.readline()
            if not line:
                raise RuntimeError("s3270 has gone")
            line = line.rstrip("\n")
            if line in ("ok", "error"):
                return data
            if line.startswith("data: "):
                data.append(line[6:])

    def screen(self):
        return self.do("Ascii()")

    def text(self):
        return "\n".join(line.rstrip() for line in self.screen())

    def type(self, text):
        self.do('String("' + text.replace("\\", "\\\\").replace('"', '\\"') +
                '")')

    def key(self, key):
        """Press Enter, Clear, PF(n) or PA(n)."""
        if key[-1] != ")":
            key += "()"
        self.do(key)

    def enter(self, text=""):
        if text:
            self.type(text)
        self.key("Enter")

    def wait(self, text, seconds=15):
        end = time.time() + seconds
        while True:
            screen = self.text()
            if text in screen:
                return screen
            if time.time() > end:
                raise TimeoutError(f"screen never showed: {text}\n{screen}")
            time.sleep(0.05)

    def wait_state(self, state):
        """Wait for the status line, row 22, to begin with a word."""
        end = time.time() + 15
        while not self.screen()[21][1:].startswith(state):
            if time.time() > end:
                raise TimeoutError(f"state never became {state}\n" +
                                   self.text())
            time.sleep(0.05)

    def settle(self):
        """Page on until the terminal is ready for a command."""
        end = time.time() + 20
        while not self.screen()[21][1:].startswith("READY"):
            if self.screen()[21][1:].startswith("MORE"):
                self.enter()
            time.sleep(0.1)
            if time.time() > end:
                raise TimeoutError("never settled\n" + self.text())

    def run(self, command):
        """Give a command and return all the screens it fills."""
        self.wait_state("READY")
        self.enter(command)
        time.sleep(0.15)
        pages = ""
        while True:
            state = self.screen()[21][1:]
            if state.startswith("MORE"):
                pages += self.text() + "\n"
                self.enter()
                time.sleep(0.1)
            elif state.startswith("READY"):
                return pages + self.text()
            else:
                time.sleep(0.05)

    def type_script(self, name, lines):
        """Make a script with INPUT."""
        self.wait_state("READY")
        self.enter(f"input exec({name})")
        for line in lines + ["."]:
            self.wait_state("INPUT")
            self.enter(line)
            time.sleep(0.1)
        self.wait_state("READY")

    def first_user(self, name, password):
        """Answer the questions of a system without users."""
        self.wait("Choose a user name")
        self.wait_state("INPUT")
        self.enter(name)
        for question in ("New password", "same again"):
            self.wait(question)
            self.wait_state("PASSWORD")
            self.enter(password)
        self.wait_state("READY")

    def add_user(self, name, password):
        """Add a user, as one who may."""
        self.wait_state("READY")
        self.enter("adduser " + name)
        for question in ("New password", "same again"):
            self.wait(question)
            self.wait_state("PASSWORD")
            self.enter(password)
        self.wait(f"User {name.upper()} added")
        self.wait_state("READY")

    def logon(self, user, password):
        self.wait("Enter LOGON")
        self.wait_state("INPUT")
        self.enter(user)
        self.wait_state("PASSWORD")
        self.enter(password)
        self.wait_state("READY")

    def close(self):
        try:
            self.process.stdin.write("Quit()\n")
            self.process.stdin.flush()
            self.process.wait(5)
        except (OSError, subprocess.TimeoutExpired):
            self.process.kill()
