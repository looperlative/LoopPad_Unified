# Build for padd, the LP1 pad daemon.
#
# Kept plain so the same Makefile serves Buildroot (which passes CC/CFLAGS from
# the toolchain wrapper) and a bench cross-build:
#
#   make CC=<output>/host/bin/aarch64-buildroot-linux-gnu-gcc \
#        CFLAGS="--sysroot=<output>/staging"

CC      ?= gcc
CFLAGS  ?= -O2

# "override", because both Buildroot and the bench command line pass CFLAGS as a
# make variable, and a command-line assignment silently discards a plain "+=".
# Without this the warnings below are quietly switched off in exactly the two
# builds that matter.
override CFLAGS += -Wall -Wextra -std=gnu11

# -lrt for shm_open/shm_unlink in sysmsg.c. Harmless on glibc versions that have
# folded them into libc.
override LDLIBS += -lpthread -li2c -lm -lrt

OBJS = padd.o pad_led.o pad_gpio.o hmi_link.o launchpad.o lp_midi.o sysmsg.o

all: padd looppad-bootkeys

padd: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

# Boot-time mode buttons, run by S06boardvariant. Same pad driver as padd.
looppad-bootkeys: bootkeys.o pad_led.o pad_gpio.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ bootkeys.o pad_led.o pad_gpio.o $(LDLIBS)

padd.o:      padd.c pad_led.h hmi_link.h launchpad.h lp_midi.h sysmsg.h lp1_shm.h
bootkeys.o:  bootkeys.c pad_led.h
pad_led.o:   pad_led.c pad_led.h bcmhw.h
pad_gpio.o:  pad_gpio.c bcmhw.h
hmi_link.o:  hmi_link.c hmi_link.h
launchpad.o: launchpad.c launchpad.h lp_midi.h
lp_midi.o:   lp_midi.c lp_midi.h
sysmsg.o:    sysmsg.c sysmsg.h modhost/sys_host.h modhost/mod-semaphore.h

clean:
	rm -f padd looppad-bootkeys bootkeys.o $(OBJS)

.PHONY: all clean
