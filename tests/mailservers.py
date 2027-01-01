# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Real mail servers for tests/internet.py: Postfix or Exim, and Dovecot"""
import email
import email.policy
import glob
import os
import pwd
import shutil
import socket
import subprocess
import time

from tn3270 import HOST

# What each user of the servers is called, and their password
ACCOUNTS = {"alice": "tanstaaf und Käse", "bert": "second secret",
            "carol": "third secret"}
DOMAIN = "example.org"


def find(program):
    return shutil.which(program) or shutil.which(program, path="/usr/sbin")


def wait_port(port, up=True):
    end = time.time() + 15
    while True:
        try:
            socket.create_connection((HOST, port), 1).close()
            if up:
                return
        except OSError:
            if not up:
                return
        if time.time() > end:
            raise TimeoutError(f"port {port} never changed")
        time.sleep(0.1)


class Dovecot:
    """POP3, and it checks passwords for Postfix"""

    def __init__(self, folder, port, certificate, extra=""):
        self.folder = os.path.join(folder, "dovecot")
        self.port = port
        os.makedirs(self.folder, exist_ok=True)
        nobody = pwd.getpwnam("nobody")
        for name in ACCOUNTS:
            os.makedirs(f"{self.folder}/mail/{name}", exist_ok=True)
        subprocess.run(["chown", "-R", "nobody", f"{self.folder}/mail"],
                       check=True)
        with open(f"{self.folder}/users", "w", encoding="utf-8") as f:
            for name, password in ACCOUNTS.items():
                f.write(f"{name}:{{PLAIN}}{password}:{nobody.pw_uid}:"
                        f"{nobody.pw_gid}::{self.folder}/mail/{name}::\n")
        self.config = f"{self.folder}/dovecot.conf"
        with open(self.config, "w", encoding="utf-8") as f:
            f.write(f"""
base_dir = {self.folder}/run
state_dir = {self.folder}/state
log_path = {self.folder}/log
auth_verbose = yes
protocols = pop3
listen = {HOST}
ssl = yes
ssl_cert = <{certificate}.pem
ssl_key = <{certificate}.key
first_valid_uid = 1
disable_plaintext_auth = yes
auth_mechanisms = plain login apop cram-md5
mail_location = maildir:~/Maildir
pop3_uidl_format = %g
passdb {{
  driver = passwd-file
  args = scheme=PLAIN username_format=%n {self.folder}/users
}}
userdb {{
  driver = passwd-file
  args = username_format=%n {self.folder}/users
}}
service pop3-login {{
  chroot =
  inet_listener pop3 {{
    port = {port}
  }}
  inet_listener pop3s {{
    port = 995
  }}
}}
service anvil {{
  chroot =
}}
service auth {{
  unix_listener {self.folder}/auth {{
    mode = 0666
  }}
}}
{extra}
""")
        self.start()

    def start(self):
        self.process = subprocess.Popen([find("dovecot"), "-F", "-c",
                                         self.config])
        wait_port(self.port)

    def stop(self):
        self.process.terminate()
        self.process.wait()

    def files(self, name):
        return sorted(glob.glob(f"{self.folder}/mail/{name}/Maildir/new/*") +
                      glob.glob(f"{self.folder}/mail/{name}/Maildir/cur/*"))

    def messages(self, name):
        """What has come for someone, as Python reads it"""
        result = []
        for file in self.files(name):
            with open(file, "rb") as f:
                result.append(email.message_from_binary_file(
                    f, policy=email.policy.default))
        return result

    def wait_message(self, name, text, seconds=30):
        """Wait for a message with a text, and return it and its bytes."""
        end = time.time() + seconds
        while True:
            for file in self.files(name):
                with open(file, "rb") as f:
                    data = f.read()
                message = email.message_from_bytes(
                    data, policy=email.policy.default)
                if text in str(message["Subject"]):
                    return message, data
            if time.time() > end:
                raise TimeoutError(f"{name} never got: {text}")
            time.sleep(0.2)

    def drop(self, name, data):
        """Put a message in someone's mailbox."""
        for part in ("", "/new", "/cur", "/tmp"):
            os.makedirs(f"{self.folder}/mail/{name}/Maildir{part}",
                        exist_ok=True)
        # The order in the mailbox is that of the names.
        file = f"{self.folder}/mail/{name}/Maildir/new/{time.time_ns()}.x"
        with open(file, "wb") as f:
            f.write(data)
        subprocess.run(["chown", "-R", "nobody",
                        f"{self.folder}/mail/{name}"], check=True)

    def empty(self, name):
        for file in self.files(name):
            os.unlink(file)

    def log(self):
        with open(f"{self.folder}/log", encoding="utf-8") as f:
            return f.read()


class Postfix:
    def __init__(self, folder, port, dovecot, certificate, extra=""):
        self.folder = os.path.join(folder, "postfix")
        self.port = port
        os.makedirs(f"{self.folder}/etc")
        os.makedirs(f"{self.folder}/spool")
        os.makedirs(f"{self.folder}/lib")
        shutil.chown(f"{self.folder}/lib", "postfix", "postfix")
        nobody = pwd.getpwnam("nobody")
        with open(f"{self.folder}/etc/main.cf", "w", encoding="utf-8") as f:
            f.write(f"""
compatibility_level = 3.6
queue_directory = {self.folder}/spool
data_directory = {self.folder}/lib
command_directory = /usr/sbin
daemon_directory = /usr/lib/postfix/sbin
mail_owner = postfix
setgid_group = postdrop
maillog_file = {self.folder}/log
maillog_file_prefixes = {self.folder}
myhostname = mail.{DOMAIN}
mydestination =
mynetworks = 127.0.0.1/32
inet_interfaces = {HOST}
inet_protocols = ipv4
alias_maps =
local_recipient_maps =
virtual_mailbox_domains = {DOMAIN}
virtual_mailbox_base = {dovecot.folder}/mail
virtual_mailbox_maps = inline:{{ {", ".join(
    f"{{ {n}@{DOMAIN} = {n}/Maildir/ }}" for n in ACCOUNTS)} }}
virtual_minimum_uid = 1
virtual_uid_maps = static:{nobody.pw_uid}
virtual_gid_maps = static:{nobody.pw_gid}
smtpd_sasl_auth_enable = yes
smtpd_sasl_type = dovecot
smtpd_sasl_path = {dovecot.folder}/auth
smtpd_sasl_security_options = noanonymous, noplaintext
smtpd_sasl_tls_security_options = noanonymous
smtpd_tls_security_level = may
smtpd_tls_cert_file = {certificate}.pem
smtpd_tls_key_file = {certificate}.key
smtpd_tls_loglevel = 1
smtpd_recipient_restrictions = permit_sasl_authenticated, reject
smtpd_relay_restrictions = permit_sasl_authenticated, reject
smtpd_helo_required = yes
strict_rfc821_envelopes = yes
smtpd_forbid_bare_newline = yes
smtpd_forbid_unauth_pipelining = yes
default_transport = error:no mail leaves the test
message_size_limit = 200000
{extra}
""")
        with open(f"{self.folder}/etc/master.cf", "w",
                  encoding="utf-8") as f:
            f.write(f"""
{HOST}:{port} inet n - n - - smtpd
{HOST}:465 inet n - n - - smtpd -o smtpd_tls_wrappermode=yes
tlsmgr unix - - n 1000? 1 tlsmgr
cleanup unix n - n - 0 cleanup
qmgr unix n - n 300 1 qmgr
rewrite unix - - n - - trivial-rewrite
bounce unix - - n - 0 bounce
defer unix - - n - 0 bounce
trace unix - - n - 0 bounce
error unix - - n - - error
retry unix - - n - - error
virtual unix - n n - - virtual
anvil unix - - n - 1 anvil
postlog unix-dgram n - n - 1 postlogd
proxymap unix - - n - - proxymap
""")
        self.start()

    def run(self, command):
        subprocess.run([find("postfix"), "-c", f"{self.folder}/etc", command],
                       check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)

    def start(self):
        self.run("start")
        wait_port(self.port)

    def stop(self):
        self.run("stop")
        wait_port(self.port, False)

    def log(self):
        with open(f"{self.folder}/log", encoding="utf-8") as f:
            return f.read()
