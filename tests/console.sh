#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
#
# Test logon, commands and EXEC by typing at the operator console.
# Run by "make check".

HERCULES=${HERCULES:-hercules}
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failed=0
disk=$work/disk.fba
log=$work/log
cp build/tims.fba "$disk"
sed -e "s|disk/tims.fba|$disk|" -e '/^CNSLPORT/d' conf/tims.cnf > "$work/cnf"

# Type the lines given on standard input. "~2" waits two seconds.
type_lines() {
	{
		printf 'ipl 0200\npause 2\n'
		sed -e 's/^~/pause /; t' -e 's|.*|/&\npause 0.3|'
		printf 'pause 1\nquit\n'
	} > "$work/rc"
	rm -f "$log"
	timeout 120 "$HERCULES" -f "$work/cnf" -r "$work/rc" -o "$log" \
		< /dev/null > /dev/null 2>&1
	# What TIMS wrote, without the echo of what was typed
	sed -n 's|^..:..:.. /||p' "$log" > "$work/out"
}

expect() {	# DESCRIPTION LINE [TIMES]
	found=$(grep -cFx -- "$2" "$work/out")
	if [ "$found" -eq "${3:-1}" ]; then
		echo "ok    $1"
	else
		echo "FAIL  $1: found $found times: $2"
		failed=1
	fi
}

type_lines << 'END'
alice
correct horse
correct horse
~1
LANGUAGE one two  three
INPUT WORDS
pear
apple

fig
.
ASSIGN INPUT WORDS
ASSIGN OUTPUT SORTED
SORT
TYPE SORTED
TYPE SYSTEM.USERS(ALICE)
VICTIM L
~1
cancel
SAY still here
ADDUSER BOB
bobs password
bobs password
~1
ADDUSER SYSTEM
RENAME SORTED LIB(ONE)
COPY LIB(ONE) LIB(TWO)
DELETE LIB
DELETE LIB(ONE)
LIST LIB(T*)
SHUTDOWN
END
expect "EXEC language" "LANGUAGE ended with 0 failures"
expect "EXEC stops at an error" "LANGUAGE stopped at line 70 with return code 8"
expect "an empty line is not lost, nor the one after it" "4 lines written to ALICE.WORDS"
if tr '\n' ',' < "$work/out" | grep -q ', ,apple,fig,pear,READY'; then
	echo "ok    SORT through assigned names"
else
	echo "FAIL  SORT through assigned names"
	failed=1
fi
expect "password hashes are out of reach" "SYSTEM.USERS(ALICE): you are not allowed to do that"
expect "CANCEL stops a program" "VICTIM was cancelled"
expect "and the session goes on" "still here"
expect "reserved user names" "SYSTEM cannot be a user name"
expect "a full library is not deleted" "ALICE.LIB: already exists or is not empty"
expect "a member is" "ALICE.LIB(ONE) deleted"
expect "orderly shutdown" "TIMS has shut down. It is safe to stop the machine."

type_lines << 'END'
LOGON ALICE
wrong horse
~1
LOGON NOBODY
correct horse
~1
LOGON BOB
bobs password
~1
TYPE ALICE.WORDS
DELETE ALICE.WORDS
DELETE SYSTEM.HELP
ADDUSER EVE
SHUTDOWN
RUN ALICE.LIB(TWO)
LOGOFF
END
expect "wrong password and unknown user look the same" "User name or password is wrong" 2
expect "users keep out of each other's datasets" "ALICE.WORDS: you are not allowed to do that" 2
expect "SYSTEM datasets are protected" "SYSTEM.HELP: you are not allowed to do that"
expect "adding users takes a privilege" "This needs the USERADM privilege"
expect "so does shutdown" "This needs the OPERATOR privilege"
expect "logoff" "BOB logged off"

${PYTHON:-python3} tools/mkdisk.py check "$disk" > /dev/null
if [ $? -eq 0 ]; then echo "ok    volume is sound"; else
	echo "FAIL  volume is sound"; failed=1; fi
[ $failed -eq 0 ] || sed 's/^/      /' "$work/out"
exit $failed
