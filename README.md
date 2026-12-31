# TIMS

TIMS, the Time-sharing Interactive Multi-user System, is a new operating
system for 64-bit z/Architecture. It runs in the Hercules emulator and is
meant to feel like a classic mainframe.

**Status:** milestone 8 of 14. Several users can log on at 3270
terminals, edit datasets on a full screen, run programs and scripts, and
submit batch jobs and printing.

## Building

On a GNU/Linux system you need GNU make, Python 3, and GCC and binutils
for `s390x`. On Debian-based systems the last two are the packages
`gcc-s390x-linux-gnu` and `binutils-s390x-linux-gnu`.

    make

This creates `disk/tims.fba`, a bootable disk. Building again upgrades
TIMS on that disk and keeps your own datasets, and `make clean` leaves it
alone. Shut TIMS down before you build. For a fresh start, delete the
file.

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
which Hercules writes to `disk/printer.txt`.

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

## Testing

    make check

This boots TIMS under several configurations, including ones that must
fail, works at its console and at 3270 terminals, and kills it in the
middle of disk writes. It takes a few minutes, and needs `s3270`, the
scriptable terminal from the x3270 family.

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
| `tools/`      | `mkdisk.py`, which builds and checks volumes   |
| `conf/`       | Hercules configuration                         |
| `tests/`      | Boot tests                                     |

## Licence

Copyright (C) 2026 The TIMS contributors

TIMS is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any
later version. It comes with ABSOLUTELY NO WARRANTY. See `COPYING`.
