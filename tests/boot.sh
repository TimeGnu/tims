#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
#
# Boot TIMS in Hercules under several configurations and check what the
# operator would see. Run it with "make check".

HERCULES=${HERCULES:-hercules}
PYTHON=${PYTHON:-python3}
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failed=0

# boot NAME DISK COMMANDS [SED-EDIT]
# Edit a copy of the standard configuration, IPL, and keep the log.
boot() {
	log=$work/$1.log
	sed -e "s|build/tims.fba|$2|" -e "/^CNSLPORT/d" -e "${4:-}" \
		conf/tims.cnf > "$work/$1.cnf"
	printf '%s\nquit\n' "$3" > "$work/$1.rc"
	timeout 60 "$HERCULES" -f "$work/$1.cnf" -r "$work/$1.rc" \
		-o "$log" < /dev/null > /dev/null 2>&1
}

# expect DESCRIPTION PATTERN
expect() {
	if grep -q -- "$2" "$log" 2> /dev/null; then
		echo "ok    $1"
	else
		echo "FAIL  $1 (no match for: $2)"
		tail -n 25 "$log" 2> /dev/null | sed 's/^/      /'
		failed=1
	fi
}

ipl='ipl 0200
pause 3'
wait='disabled wait state 0002000180000000 0000000000000'

boot normal build/tims.fba "$ipl
ext
pause 2
ext
pause 1
restart
pause 1"
expect "boots and names its devices" "Loaded from device 0200, console 0009"
expect "finds 256 MB"                "main storage 256 MB"
expect "clock ticks at the right rate" "/Clock: 1[01] ticks in 1\.[01]"
expect "knows the date"              "/$(date -u +%Y-%m-%d) ..:..:.. UTC, up"
up=$(sed -n 's/.*UTC, up \([0-9]*\) seconds.*/\1/p' "$log" | tr '\n' ' ')
set -- $up
if [ $# -eq 3 ] && [ "$2" -gt "$1" ] && [ "$3" -gt "$2" ]; then
	echo "ok    external key shows the time moving on"
else
	echo "FAIL  external key shows the time moving on (uptimes: $up)"
	failed=1
fi
expect "restart key stops cleanly"   "${wait}000"

boot storage build/tims.fba "$ipl" 's/^MAINSIZE.*/MAINSIZE 24/'
expect "finds 24 MB"                 "main storage 24 MB"

boot moved build/tims.fba 'ipl 0A80
pause 3' 's/^0200/0A80/; s/^0009/001F/'
expect "does not assume device numbers" "device 0A80, console 001F"

boot noconsole build/tims.fba "$ipl" '/^0009/d'
expect "no console: wait code E03"   "${wait}E03"

boot oldcpu build/tims.fba "facility disable 034
$ipl"
expect "CPU too old: wait code E02"  "${wait}E02"

boot esa build/tims.fba "$ipl" 's/^ARCHLVL.*/ARCHLVL ESA\/390/'
expect "switches up from ESA/390"    "TIMS is ready"

# Hercules cannot emulate a CPU with no z/Architecture mode, so make the
# switch fail instead: replace its SIGP order with an invalid one.
"$PYTHON" - build/supervisor.bin "$work/nozarch.bin" << 'END'
import sys
data = open(sys.argv[1], "rb").read()
order = bytes.fromhex("ae130012")
assert data.count(order) == 1
open(sys.argv[2], "wb").write(data.replace(order, bytes.fromhex("ae1300ff")))
END
"$PYTHON" tools/mkdisk.py "$work/nozarch.bin" "$work/nozarch.fba" > /dev/null
boot nozarch "$work/nozarch.fba" "$ipl" 's/^ARCHLVL.*/ARCHLVL ESA\/390/'
expect "no z/Architecture: wait code E01" "disabled wait state .*80000E01"

# A supervisor that takes several disk reads must load completely.
"$PYTHON" - build/supervisor.bin "$work/big.bin" << 'END'
import sys
data = open(sys.argv[1], "rb").read()
open(sys.argv[2], "wb").write(data.ljust(200000 - 8, b"\0")
                              + bytes.fromhex("54494d53c0dec0de"))
END
"$PYTHON" tools/mkdisk.py "$work/big.bin" "$work/big.fba" > /dev/null
boot big "$work/big.fba" "$ipl
r 40d38.8"
expect "large supervisor boots"      "TIMS is ready"
expect "large supervisor fully loaded" "5449[ ]*4D53 *C0DE[ ]*C0DE"

address=$(${NM:-s390x-linux-gnu-nm} build/fault/supervisor.elf |
	sed -n 's/ T test_fault$//p' | tr a-f A-F)
boot fault build/fault/tims.fba "$ipl"
expect "reports a program check"     "program check 0001 (operation) at $address"
expect "shows the call chain"        "called from 0000000000010"
expect "then stops: wait code E05"   "${wait}E05"

boot badstack build/badstack/tims.fba "$ipl"
expect "survives a damaged stack pointer" "TIMS cannot continue. Wait code E05"

[ $failed -eq 0 ] && echo "All tests passed."
exit $failed
