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
pause 2'
wait='disabled wait state 0002000180000000 0000000000000'

boot normal build/tims.fba "$ipl"
expect "boots and names its devices" "Loaded from device 0200, console 0009"
expect "finds 256 MB"                "main storage 256 MB"
expect "stops cleanly"               "${wait}000"

boot storage build/tims.fba "$ipl" 's/^MAINSIZE.*/MAINSIZE 24/'
expect "finds 24 MB"                 "main storage 24 MB"

boot moved build/tims.fba 'ipl 0A80
pause 2' 's/^0200/0A80/; s/^0009/001F/'
expect "does not assume device numbers" "device 0A80, console 001F"

boot noconsole build/tims.fba "$ipl" '/^0009/d'
expect "no console: wait code E03"   "${wait}E03"

boot oldcpu build/tims.fba "facility disable 034
$ipl"
expect "CPU too old: wait code E02"  "${wait}E02"

boot esa build/tims.fba "$ipl" 's/^ARCHLVL.*/ARCHLVL ESA\/390/'
expect "switches up from ESA/390"    "Hello from the supervisor"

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
expect "large supervisor boots"      "Hello from the supervisor"
expect "large supervisor fully loaded" "5449[ ]*4D53 *C0DE[ ]*C0DE"

[ $failed -eq 0 ] && echo "All tests passed."
exit $failed
