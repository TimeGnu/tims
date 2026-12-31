# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors

VERSION  := 0.9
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
	volume.o dataset.o terminal.o display.o service.o printer.o \
	console.o ebcdic.o)
LIBRARY  := $(addprefix $(P)/lib/,start.o string.o format.o dataset.o text.o \
	scrypt.o screen.o mailbox.o)
PROGRAMS := $(addprefix $(P)/,count victim selftest disktest \
	command sort spool spool-crash edit \
	mail mailer)

.PHONY: all run check clean
.SECONDARY:
all: disk/tims.fba

.PHONY: test-disk
test-disk: $(B)/tims.fba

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

# The tests also use a spool that crashes on request.
SPOOL ?= spool

SYSTEM := "SYSTEM.PROGRAMS(COMMAND)=$(P)/command" \
	"SYSTEM.PROGRAMS(SORT)=$(P)/sort" \
	"SYSTEM.PROGRAMS(SPOOL)=$(P)/$(SPOOL)" \
	"SYSTEM.PROGRAMS(EDIT)=$(P)/edit" \
	"SYSTEM.PROGRAMS(MAIL)=$(P)/mail" \
	"SYSTEM.PROGRAMS(MAILER)=$(P)/mailer" \
	--text SYSTEM.HELP=system/help.txt "SYSTEM.EXEC(DEMO)=system/demo.exec"

# The disk you work with. It keeps your own datasets when it is rebuilt.
disk/tims.fba: $(B)/supervisor.bin $(PROGRAMS) $(wildcard system/*) \
		tools/mkdisk.py
	@mkdir -p $(@D)
	$(PYTHON) tools/mkdisk.py build $@ $< $(SYSTEM)

# Disks for tests always start afresh.
$(B)/tims.fba: $(B)/supervisor.bin $(PROGRAMS) $(wildcard system/*) \
		tools/mkdisk.py
	$(PYTHON) tools/mkdisk.py build --fresh $@ $< \
		"SYSTEM.PROGRAMS(DISKTEST)=$(P)/disktest" \
		"SYSTEM.PROGRAMS(VICTIM)=$(P)/victim" $(SYSTEM) \
		"SYSTEM.EXEC(LANGUAGE)=tests/language.exec"

$(P)/lib/%.o: lib/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/lib/%.o: lib/%.S Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/spool-crash.o: programs/spool.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -DTEST_CRASH -c -o $@ $<

$(P)/%.o: programs/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/command: $(addprefix $(P)/parts/,command.o logon.o names.o \
		commands.o batch.o exec.o) $(LIBRARY)
	$(CC) $(PROGRAM_LDFLAGS) -o $@ $^ -lgcc

$(P)/parts/%.o: programs/command/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

$(P)/%: $(P)/%.o $(LIBRARY)
	$(CC) $(PROGRAM_LDFLAGS) -o $@ $^ -lgcc

# Starts Hercules; type "ipl 0200" at its prompt.
run: all
	$(HERCULES) -f conf/tims.cnf

check: all test-disk
	$(MAKE) B=build/fault EXTRA_CFLAGS=-DTEST_FAULT test-disk
	$(MAKE) B=build/svc EXTRA_CFLAGS=-DTEST_SVC test-disk
	$(MAKE) B=build/machine EXTRA_CFLAGS=-DTEST_MACHINE test-disk
	$(MAKE) B=build/crash SPOOL=spool-crash test-disk
	$(MAKE) B=build/badstack EXTRA_CFLAGS=-DTEST_BAD_STACK test-disk
	$(MAKE) B=build/sessions EXTRA_CFLAGS=-DTEST_SESSIONS test-disk
	$(MAKE) B=build/large EXTRA_CFLAGS=-DTEST_LARGE test-disk
	$(MAKE) B=build/disk EXTRA_CFLAGS=-DTEST_DISK='\"AUTO\"' test-disk
	$(MAKE) B=build/churn EXTRA_CFLAGS=-DTEST_DISK='\"CHURN\"' test-disk
	HERCULES="$(HERCULES)" PYTHON="$(PYTHON)" sh tests/disk.sh
	HERCULES="$(HERCULES)" PYTHON="$(PYTHON)" sh tests/console.sh
	HERCULES="$(HERCULES)" $(PYTHON) tests/terminals.py
	HERCULES="$(HERCULES)" $(PYTHON) tests/batch.py
	HERCULES="$(HERCULES)" $(PYTHON) tests/service.py
	HERCULES="$(HERCULES)" $(PYTHON) tests/mail.py
	HERCULES="$(HERCULES)" NM=$(CROSS)nm sh tests/boot.sh

# Leaves your disk alone.
clean:
	rm -rf build

-include $(OBJS:.o=.d) $(wildcard $(P)/*.d $(P)/*/*.d)
