#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
#
# Test datasets: through a restart, an upgrade, and sudden crashes.
# Run by "make check". CRASHES sets how many crashes to try.

HERCULES=${HERCULES:-hercules}
PYTHON=${PYTHON:-python3}
CRASHES=${CRASHES:-10}
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
failed=0
disk=$work/disk.fba
log=$work/log

report() {	# DESCRIPTION, using the last command's status
	if [ $? -eq 0 ]; then
		echo "ok    $1"
	else
		echo "FAIL  $1"
		grep -v HHC "$log" | tail -n 20 | sed 's/^/      /'
		failed=1
	fi
}

mkdisk() {
	"$PYTHON" tools/mkdisk.py "$@"
}

sed -e "s|disk/tims.fba|$disk|; s|build/tims.fba|$disk|" -e '/^CNSLPORT/d' \
	conf/tims.cnf > "$work/cnf"

run() {
	printf 'ipl 0200\npause %s\nquit\n' "$1" > "$work/rc"
	rm -f "$log"
	timeout 60 "$HERCULES" -f "$work/cnf" -r "$work/rc" -o "$log" \
		< /dev/null > /dev/null 2>&1
}

cp build/disk/tims.fba "$disk"
run 6
grep -q "DISKTEST WRITE ended with 0 failures" "$log"
report "datasets of every format"
mkdisk check "$disk" > "$work/check" 2>&1
report "an independent check finds the volume sound"
run 4
grep -q "DISKTEST VERIFY ended with 0 failures" "$log"
report "datasets survive a restart"

mkdisk build "$disk" build/disk/supervisor.bin > /dev/null && run 4 &&
	grep -q "DISKTEST VERIFY ended with 0 failures" "$log"
report "datasets survive an upgrade"

mkdisk build "$disk" build/churn/supervisor.bin > /dev/null
i=0 bad=0 replayed=0
while [ "$i" -lt "$CRASHES" ]; do
	i=$((i + 1))
	printf 'ipl 0200\npause 60\nquit\n' > "$work/rc"
	rm -f "$log"
	"$HERCULES" -f "$work/cnf" -r "$work/rc" -o "$log" \
		< /dev/null > /dev/null 2>&1 &
	victim=$!
	n=0
	until grep -q "CHURN started" "$log" 2> /dev/null; do
		sleep 0.1
		n=$((n + 1))
		[ "$n" -gt 200 ] && break
	done
	grep -q "CHURN started" "$log" || bad=$((bad + 1))
	grep -q "Journal: finished" "$log" && replayed=$((replayed + 1))
	sleep "0.$("$PYTHON" -c 'import random; print(random.randrange(10, 99))')"
	kill -9 "$victim"
	wait "$victim" 2> /dev/null
	mkdisk check "$disk" > "$work/check" 2>&1 || {
		cat "$work/check"
		bad=$((bad + 1))
	}
done
[ "$bad" -eq 0 ]
report "$CRASHES crashes, none did damage (journal used $replayed times)"
exit $failed
