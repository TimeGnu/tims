# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors

VERSION  := 0.4
CROSS    ?= s390x-linux-gnu-
HERCULES ?= hercules
PYTHON   ?= python3

CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
B       ?= build
P       := build/programs

COMMON := -std=gnu11 -O2 -g -Wall -Wextra -Werror -Iinclude \
	-march=z10 -m64 -msoft-float -mbackchain \
	-ffreestanding -fno-stack-protector \
	-fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns \
	-MMD -MP

CFLAGS := $(COMMON) -fno-pic \
	-fno-delete-null-pointer-checks --param=min-pagesize=0 \
	$(EXTRA_CFLAGS) -DTIMS_VERSION='"$(VERSION)"'
LDFLAGS := -nostdlib -static -no-pie -Wl,--build-id=none \
	-Wl,--fatal-warnings -Wl,--no-warn-rwx-segments \
	-Wl,-T,supervisor/supervisor.ld

PROGRAM_CFLAGS  := $(COMMON) -fPIE
PROGRAM_LDFLAGS := -nostdlib -static-pie -Wl,--build-id=none \
	-Wl,--fatal-warnings -Wl,-z,noexecstack -Wl,-z,norelro -s

OBJS := $(addprefix $(B)/,head.o entry.o main.o interrupt.o failure.o \
	clock.o storage.o space.o task.o svc.o loader.o builtin.o io.o \
	volume.o dataset.o \
	console.o ebcdic.o)
LIBRARY  := $(addprefix $(P)/lib/,start.o string.o format.o dataset.o)
PROGRAMS := $(addprefix $(P)/,count victim selftest disktest)

.PHONY: all run check clean
.SECONDARY:
all: $(B)/tims.fba

$(B)/%.o: supervisor/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: supervisor/%.S Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/builtin.o: $(PROGRAMS)

$(B)/supervisor.elf: $(OBJS) supervisor/supervisor.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc

$(B)/supervisor.bin: $(B)/supervisor.elf
	$(OBJCOPY) -O binary $< $@

$(B)/tims.fba: $(B)/supervisor.bin $(PROGRAMS) tools/mkdisk.py
	$(PYTHON) tools/mkdisk.py build --fresh $@ $(B)/supervisor.bin \
		"SYSTEM.PROGRAMS(DISKTEST)=$(P)/disktest"

$(P)/lib/%.o: lib/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/lib/%.o: lib/%.S Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/%.o: programs/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/%: $(P)/%.o $(LIBRARY)
	$(CC) $(PROGRAM_LDFLAGS) -o $@ $^ -lgcc

# Starts Hercules; type "ipl 0200" at its prompt.
run: all
	$(HERCULES) -f conf/tims.cnf

check: all
	$(MAKE) B=build/fault EXTRA_CFLAGS=-DTEST_FAULT all
	$(MAKE) B=build/badstack EXTRA_CFLAGS=-DTEST_BAD_STACK all
	$(MAKE) B=build/sessions EXTRA_CFLAGS=-DTEST_SESSIONS all
	$(MAKE) B=build/large EXTRA_CFLAGS=-DTEST_LARGE all
	$(MAKE) B=build/disk EXTRA_CFLAGS=-DTEST_DISK='\"AUTO\"' all
	$(MAKE) B=build/churn EXTRA_CFLAGS=-DTEST_DISK='\"CHURN\"' all
	HERCULES="$(HERCULES)" PYTHON="$(PYTHON)" sh tests/disk.sh
	HERCULES="$(HERCULES)" NM=$(CROSS)nm sh tests/boot.sh

clean:
	rm -rf build

-include $(OBJS:.o=.d) $(wildcard $(P)/*.d $(P)/lib/*.d)
