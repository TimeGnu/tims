# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors

VERSION  := 0.2
CROSS    ?= s390x-linux-gnu-
HERCULES ?= hercules
PYTHON   ?= python3

CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
B       ?= build

CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -Werror \
	-march=z10 -m64 -msoft-float -mbackchain \
	-ffreestanding -fno-pic -fno-stack-protector \
	-fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns \
	-fno-delete-null-pointer-checks --param=min-pagesize=0 \
	$(EXTRA_CFLAGS) -DTIMS_VERSION='"$(VERSION)"' -MMD -MP
LDFLAGS := -nostdlib -static -no-pie -Wl,--build-id=none \
	-Wl,--fatal-warnings -Wl,--no-warn-rwx-segments \
	-Wl,-T,supervisor/supervisor.ld

OBJS := $(addprefix $(B)/,head.o entry.o main.o cpu.o \
	interrupt.o failure.o clock.o io.o console.o ebcdic.o)

.PHONY: all run check clean
all: $(B)/tims.fba

$(B)/%.o: supervisor/%.c Makefile | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: supervisor/%.S Makefile | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/supervisor.elf: $(OBJS) supervisor/supervisor.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc

$(B)/supervisor.bin: $(B)/supervisor.elf
	$(OBJCOPY) -O binary $< $@

$(B)/tims.fba: $(B)/supervisor.bin tools/mkdisk.py
	$(PYTHON) tools/mkdisk.py $< $@

$(B):
	mkdir -p $@

# Starts Hercules; type "ipl 0200" at its prompt.
run: all
	$(HERCULES) -f conf/tims.cnf

check: all
	$(MAKE) B=build/fault EXTRA_CFLAGS=-DTEST_FAULT all
	$(MAKE) B=build/badstack EXTRA_CFLAGS=-DTEST_BAD_STACK all
	HERCULES="$(HERCULES)" NM=$(CROSS)nm sh tests/boot.sh

clean:
	rm -rf build

-include $(OBJS:.o=.d)
