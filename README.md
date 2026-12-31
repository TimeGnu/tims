# TIMS

TIMS, the Time-sharing Interactive Multi-user System, is a new operating
system for 64-bit z/Architecture. It runs in the Hercules emulator and is
meant to feel like a classic mainframe.

**Status:** milestone 5 of 14. TIMS runs programs in protected sessions,
shares the CPU between them and keeps datasets on disk. It has no logon
or commands yet.

## Building

On a GNU/Linux system you need GNU make, Python 3, and GCC and binutils
for `s390x`. On Debian-based systems the last two are the packages
`gcc-s390x-linux-gnu` and `binutils-s390x-linux-gnu`.

    make

This creates `build/tims.fba`, a bootable disk image.

## Running

You need SDL Hercules Hyperion 4.x (tested with 4.9.1).

    make run

At the Hercules prompt, type `ipl 0200`. Once TIMS is ready, two more
Hercules commands act as keys on the operator's panel:

| Command   | Effect                                        |
| --------- | --------------------------------------------- |
| `ext`     | TIMS shows the date, time and how long it has been up |
| `restart` | TIMS stops in an orderly way                  |

Type `quit` to leave Hercules. If
Hercules is not on your path, use `make run HERCULES=/path/to/hercules`.

## Testing

    make check

This boots TIMS under several configurations, including ones that must
fail, and checks the result.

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
