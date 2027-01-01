# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors

VERSION  := 0.13
CROSS    ?= s390x-linux-gnu-
HERCULES ?= hercules
HOSTCC   ?= cc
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

# Hidden symbols need only the one kind of relocation that TIMS knows.
PROGRAM_CFLAGS  := $(COMMON) -fPIE -fvisibility=hidden
PROGRAM_LDFLAGS := -nostdlib -static-pie -Wl,--build-id=none \
	-Wl,--fatal-warnings -Wl,-z,noexecstack -Wl,-z,norelro -s

OBJS := $(addprefix $(B)/,head.o entry.o main.o interrupt.o failure.o \
	clock.o storage.o space.o task.o svc.o loader.o builtin.o io.o \
	volume.o dataset.o terminal.o display.o service.o printer.o link.o random.o \
	console.o ebcdic.o)
LIBRARY  := $(addprefix $(P)/lib/,start.o string.o format.o dataset.o text.o \
	scrypt.o screen.o mailbox.o \
	net.o encode.o mime.o)
PROGRAMS := $(addprefix $(P)/,count victim selftest disktest \
	command sort spool spool-crash edit \
	mail mailer post courier network net connect fetch irc nettest certtest)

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
	$(CC) $(LDFLAGS) -o $@ $(OBJS)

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
	"SYSTEM.PROGRAMS(POST)=$(P)/post" \
	"SYSTEM.PROGRAMS(COURIER)=$(P)/courier" \
	"SYSTEM.PROGRAMS(NETWORK)=$(P)/network" \
	"SYSTEM.PROGRAMS(NET)=$(P)/net" \
	"SYSTEM.PROGRAMS(CONNECT)=$(P)/connect" \
	"SYSTEM.PROGRAMS(FETCH)=$(P)/fetch" \
	"SYSTEM.PROGRAMS(IRC)=$(P)/irc" \
	--default SYSTEM.NETWORK=system/network.txt \
		SYSTEM.MAIL=system/mail.txt \
	--text SYSTEM.TRUST=system/trust.pem SYSTEM.HELP=system/help.txt "SYSTEM.EXEC(DEMO)=system/demo.exec"

# The disk you work with. It keeps your own datasets when it is rebuilt.
# This is done every time: a disk that you have just copied here from an
# older version looks newer than everything else.
.PHONY: disk/tims.fba
disk/tims.fba: $(B)/supervisor.bin $(PROGRAMS)
	@mkdir -p $(@D)
	$(PYTHON) tools/mkdisk.py build $@ $< $(SYSTEM)

# Disks for tests always start afresh.
$(B)/tims.fba: $(B)/supervisor.bin $(PROGRAMS) $(wildcard system/*) \
		tools/mkdisk.py
	$(PYTHON) tools/mkdisk.py build --fresh $@ $< \
		"SYSTEM.PROGRAMS(DISKTEST)=$(P)/disktest" \
		"SYSTEM.PROGRAMS(NETTEST)=$(P)/nettest" \
		"SYSTEM.PROGRAMS(CERTTEST)=$(P)/certtest" \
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
	$(CC) $(PROGRAM_LDFLAGS) -o $@ $^

$(P)/parts/%.o: programs/command/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(PROGRAM_CFLAGS) -c -o $@ $<

# The network service has lwIP in it, whose code is not held to our
# warnings.
LWIP := third_party/lwip/src
LWIP_OBJS := $(patsubst $(LWIP)/%.c,$(P)/lwip/%.o,\
	$(wildcard $(LWIP)/core/*.c $(LWIP)/core/ipv4/*.c))
LWIP_CFLAGS := $(PROGRAM_CFLAGS) -Ithird_party/port -I$(LWIP)/include

$(P)/network: $(addprefix $(P)/parts/,network.o libc.o) $(LWIP_OBJS) $(LIBRARY)
	$(CC) $(PROGRAM_LDFLAGS) -o $@ $^

$(P)/parts/%.o: programs/network/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(LWIP_CFLAGS) -c -o $@ $<

$(P)/lwip/%.o: $(LWIP)/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(LWIP_CFLAGS) -w -c -o $@ $<

# These can encrypt their connections, with Mbed TLS. They get only those of
# its functions that they use.
MBEDTLS := third_party/mbedtls
MBEDTLS_OBJS := $(patsubst $(MBEDTLS)/%.c,$(P)/mbedtls/%.o,\
	$(wildcard $(MBEDTLS)/library/*.c $(MBEDTLS)/crypto/src/*.c))
# Without -nostdinc, it would find headers that are for GNU/Linux.
MBEDTLS_CFLAGS := $(PROGRAM_CFLAGS) -ffunction-sections -fdata-sections \
	-nostdinc -isystem $(shell $(CC) -print-file-name=include) \
	-Ithird_party/port -isystem $(MBEDTLS)/include \
	-isystem $(MBEDTLS)/library -isystem $(MBEDTLS)/crypto/include \
	-isystem $(MBEDTLS)/crypto/private -isystem $(MBEDTLS)/crypto/src \
	-DMBEDTLS_CONFIG_FILE='"tls_config.h"' \
	-DTF_PSA_CRYPTO_CONFIG_FILE='"tls_crypto_config.h"'

$(addprefix $(P)/,connect fetch irc courier certtest): $(P)/%: $(P)/%.o \
		$(P)/secure/channel.o $(P)/secure/libc.o $(MBEDTLS_OBJS) \
		$(LIBRARY)
	$(CC) $(PROGRAM_LDFLAGS) -Wl,--gc-sections -o $@ $^

$(P)/secure/channel.o: lib/channel.c Makefile
	@mkdir -p $(@D)
	$(CC) $(MBEDTLS_CFLAGS) -c -o $@ $<

$(P)/certtest.o: programs/certtest.c Makefile
	@mkdir -p $(@D)
	$(CC) $(MBEDTLS_CFLAGS) -c -o $@ $<

$(P)/secure/libc.o: programs/network/libc.c Makefile
	@mkdir -p $(@D)
	$(CC) $(MBEDTLS_CFLAGS) -c -o $@ $<

$(P)/mbedtls/%.o: $(MBEDTLS)/%.c Makefile $(wildcard third_party/port/tls*.h)
	@mkdir -p $(@D)
	$(CC) $(MBEDTLS_CFLAGS) -w -c -o $@ $<

$(P)/%: $(P)/%.o $(LIBRARY)
	$(CC) $(PROGRAM_LDFLAGS) -o $@ $^

# Starts Hercules; type "ipl 0200" at its prompt.
run:
	@test -f disk/tims.fba || $(MAKE) all
	$(HERCULES) -f conf/tims.cnf

# The code that reads messages from strangers, with everything checked. On
# z/Architecture char is unsigned.
$(B)/host/mime: tests/host/mime.c lib/mime.c lib/encode.c \
		$(wildcard include/tims/*.h tests/host/tims/*.h)
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O1 -g -Wall -Wextra -funsigned-char \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-Itests/host -Iinclude -o $@ $(filter %.c,$^)

# Distributions build libgcc for a newer processor than the z10 that TIMS
# wants, so we do not link it, and see that nothing else brings in the
# vector registers that came later.
.PHONY: check-processor
check-processor: $(B)/supervisor.bin $(PROGRAMS)
	@for f in $(B)/supervisor.elf $(PROGRAMS); do \
		if $(CROSS)objdump -d $$f | grep '%v[0-9]' | head -3 | \
		   grep .; then echo "FAIL  $$f needs more than a z10"; \
		   exit 1; fi; done; echo "ok    nothing needs more than a z10"

check: test-disk $(B)/host/mime check-processor
	$(PYTHON) tests/mime.py $(B)/host/mime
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
	HERCULES="$(HERCULES)" $(PYTHON) tests/network.py
	HERCULES="$(HERCULES)" $(PYTHON) tests/fetch.py
	HERCULES="$(HERCULES)" $(PYTHON) tests/irc.py
	HERCULES="$(HERCULES)" $(PYTHON) tests/internet.py
	HERCULES="$(HERCULES)" $(PYTHON) -W ignore tests/tls.py
	HERCULES="$(HERCULES)" NM=$(CROSS)nm sh tests/boot.sh

# Leaves your disk alone.
clean:
	rm -rf build

-include $(OBJS:.o=.d) $(wildcard $(P)/*.d $(P)/*/*.d $(P)/*/*/*.d)
