# TIMS

TIMS, the Time-sharing Interactive Multi-user System, is a new operating
system for 64-bit z/Architecture. It runs in the Hercules emulator and is
meant to feel like a classic mainframe.

**Status:** milestone 10 of 14. Several users can log on at 3270
terminals, edit datasets on a full screen, run programs, scripts and
batch jobs, send each other mail, and use TCP/IP.

## Building

On a GNU/Linux system you need GNU make, Python 3, and GCC and binutils
for `s390x`. On Debian-based systems the last two are the packages
`gcc-s390x-linux-gnu` and `binutils-s390x-linux-gnu`.

    make

This creates `disk/tims.fba`, a bootable disk. Building again upgrades
TIMS on that disk and keeps your own datasets, and `make clean` leaves it
alone. To bring your datasets to a new version, copy your old
`disk/tims.fba` into its folder and run `make` there. Shut TIMS down before
you build. For a fresh start, delete the file.

## Running

You need SDL Hercules Hyperion 4.x (tested with 4.9.1).

    make run

At the Hercules prompt, type `ipl 0200`. If Hercules is not on your path,
use `make run HERCULES=/path/to/hercules`.

Anything that begins with a slash goes to TIMS; the rest are commands to
Hercules. So to list your datasets, type `/list`. The first time, TIMS
asks you to choose a user name and password. Then try:

    /help
    /demo
    /type system.help
    /shutdown

The editor does not work here, as it needs a 3270 terminal.

After `/shutdown`, type `quit` to leave Hercules.

### 3270 terminals

This is the comfortable way to use TIMS. Connect any 3270 emulator, such
as the free x3270 or c3270, to port 3270 on the machine that runs
Hercules:

    c3270 localhost:3270

Up to 8 users can connect, or more if you add devices to
`conf/tims.cnf`. The keys are:

| Key         | Effect                                       |
| ----------- | -------------------------------------------- |
| Enter       | Give a command; show the next page           |
| PF1         | Help                                         |
| PF3         | Log off                                      |
| PF7, PF8    | Scroll back and forward                      |
| PF12        | Bring back the last command, to change it    |
| PA1         | Stop the running program                     |
| Clear       | Start with an empty screen                   |

To write something, try `EDIT NOTES`; PF1 explains the editor, and PF3
saves and leaves. `SUBMIT command` runs any command as a batch job, whose
output goes to your `SPOOL` library. `PRINT dataset` prints on the 1403,
which Hercules writes to `disk/printer.txt`. `MAIL` shows your mail, and
`MAIL BOB` writes to Bob.

Closing the connection logs you off. Hercules listens on every network
interface and nothing is encrypted, so do not leave the port open to
networks you do not trust.

### The console

The console shows passwords as you type them, and Hercules writes what
you type to its log if you keep one. Use a password that you use nowhere
else.

Two Hercules commands act as keys on the operator's panel:

| Command   | Effect                                                |
| --------- | ----------------------------------------------------- |
| `ext`     | TIMS shows the date, time and how long it has been up |
| `restart` | TIMS stops at once, without logging anyone off        |

## Networking

TIMS reaches the network over a private link to the machine that runs
Hercules, which passes its packets on. On GNU/Linux:

1. In `conf/tims.cnf`, take away the `#` in front of `0E20.2 CTCI`.
2. Create the link. Your user name goes into it, so that Hercules can use
   it without being root:

       sudo ip tuntap add dev tims0 mode tun user $USER
       sudo ip addr add 192.168.200.1 peer 192.168.200.2 dev tims0
       sudo ip link set tims0 up

3. Pass packets on to the internet. Put the name of your own network
   interface for `eth0`; `ip route` shows it after `dev`:

       sudo sysctl net.ipv4.ip_forward=1
       sudo iptables -t nat -A POSTROUTING -s 192.168.200.0/24 -o eth0 -j MASQUERADE
       sudo iptables -A FORWARD -s 192.168.200.0/24 -j ACCEPT
       sudo iptables -A FORWARD -d 192.168.200.0/24 -m state --state RELATED,ESTABLISHED -j ACCEPT

Steps 2 and 3 last until the next restart of the machine. Hercules says
"Permission denied" for `/dev/net/tun` if that is closed to ordinary
users; on most systems it is not.

Hercules can also create the link itself, with a helper that runs as root.
That is not recommended: when an ordinary user starts Hercules 4.9.1, it
fails about half of the time.

Then, in TIMS:

    NET                         the state of the network
    NET PING 9.9.9.9
    NET LOOKUP www.gnu.org
    FETCH https://host/file NAME
                                copy a file into your dataset NAME; add
                                TEXT if it consists of lines
    IRC host nickname           chat; needs a 3270
    CONNECT host port TLS       talk to a server in lines of text; without
                                TLS it is not encrypted

If the addresses 192.168.200.x are in use on your network, choose others
in steps 2 and 3 and, with `EDIT SYSTEM.NETWORK`, in TIMS. It also names
the name servers.

In IRC, `/join #channel` enters a channel, and what you type then goes to
everyone in it. PF1 shows the other commands and PF3 leaves. Each channel
and each person who writes to you alone has a window; PF10 and PF11 go
through them. IRC uses port 6697 and encrypts; for another port, write
`IRC host:port`. If a server has no encryption, add `PLAIN` at the end; the
usual port is then 6667.

### Internet mail

Each user has an account of their own with a provider. In TIMS:

    MAIL SETUP                  asks for your address, servers and password
    MAIL CHECK                  send and collect now, and say how it went
    MAIL someone@example.org    write a message
    MAIL                        read what has come
    MAIL QUEUE                  what has not been sent yet, and why
    MAIL CANCEL n               take a message out of the queue
    MAIL SAVE n part name       copy a file that came with message n

TIMS sends by SMTP (RFC 5321 and 6409) and collects by POP3 (RFC 1939),
every ten minutes. If a server does not answer, it tries again for five
days. `EDIT SYSTEM.MAIL` changes these times; then they count from the next
round.

MAIL SETUP asks whether to insist on encryption. Say yes unless you have a
reason not to. Then the usual ports are 465 and 995, where everything is
encrypted from the start (RFC 8314). If your provider names port 587 or 110,
write `host:587` or `host:110`, and TIMS begins with STARTTLS or STLS there.
It sends neither password nor mail before the connection is safe. Many
providers want a separate password for mail programs, and some accept none
at all; those do not work.

If you do not insist, TIMS still encrypts when the server offers it. When
not, it proves the password without sending it, if the server can do that
(APOP or CRAM-MD5), and otherwise refuses, unless you have allowed it.

The password is in `MAIL.ACCOUNT`, which only you can read in TIMS, but it is
not encrypted there: whoever has the disk file has the password.

Messages can contain anything that is text. Files can be received but not
sent yet.

### Encryption

TIMS encrypts with TLS 1.3 or 1.2. It always checks that the server has a
certificate for its name from someone in `SYSTEM.TRUST`, which is the list
that Mozilla's programs use. There is no way to go on without. To trust
someone else as well, such as an authority of your own, put their
certificates in `SYSTEM.TRUST.LOCAL`, in PEM format:

    FETCH http://192.168.200.1/ca.pem SYSTEM.TRUST.LOCAL TEXT

Two things matter for this to be safe. The clock of the machine that runs
Hercules has to be right, as certificates are valid only for a time. And the
processor has to have true random numbers; TIMS refuses to encrypt without.
Hercules has them, and takes them from your system.

What goes between your 3270 and Hercules is not encrypted.

## Testing

    make check

This boots TIMS under several configurations, including ones that must
fail, works at its console and at 3270 terminals, and kills it in the
middle of disk writes. It takes a few minutes, and needs `s3270`, the
scriptable terminal from the x3270 family. The network tests also need
root, `iproute2`, `dnsmasq`, `nginx`, `ngircd`,
`inspircd`, `postfix`, `dovecot-pop3d` and `openssl`, and are skipped
without. They do not use the internet.

## Wait codes

When TIMS stops, the last digits of the disabled wait PSW say why.

| Code | Meaning                                     |
| ---- | ------------------------------------------- |
| 000  | Orderly stop                                |
| E01  | The CPU has no z/Architecture mode          |
| E02  | The CPU is older than z10                   |
| E03  | No 3215 or 1052 console was found           |
| E04  | The console was found but cannot be written |
| E05  | Unexpected program check                    |
| E06  | The hardware reported a fault               |
| E07  | An interrupt that nothing asked for         |
| E08  | The system volume cannot be used            |

For E05 to E07, the console also shows the PSW, registers and call
chain. To turn an address into a source line, use:

    s390x-linux-gnu-addr2line -f -e build/supervisor.elf ADDRESS

## Source layout

| Path          | Contents                                       |
| ------------- | ---------------------------------------------- |
| `supervisor/` | The supervisor; `head.S` is the entry point    |
| `include/`    | Interface between programs and the supervisor  |
| `lib/`        | Library linked into every program              |
| `system/`     | Scripts and text for the system volume         |
| `programs/`   | Programs                                       |
| `third_party/`| lwIP, and what fits it to TIMS                 |
| `tools/`      | `mkdisk.py`, which builds and checks volumes   |
| `conf/`       | Hercules configuration                         |
| `tests/`      | Boot tests                                     |

## Licence

Copyright (C) 2026 The TIMS contributors

TIMS is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any
later version. It comes with ABSOLUTELY NO WARRANTY. See `COPYING`.

lwIP, in `third_party/lwip/`, has a licence of its own that is compatible
with this one.
