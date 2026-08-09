################################################################################
#
# mod-host
#
# MOD Audio's LV2 host. Runs plugins in a JACK client and is driven over a TCP
# socket (default 5555, feedback on 5556) with a simple line protocol:
#
#   add <lv2-uri> <instance>      remove <instance>
#   connect <origin> <dest>       param_set <instance> <symbol> <value>
#
# mod-ui drives it; it is also usable standalone with netcat, which is the
# quickest way to prove the host works before bringing the UI into the picture.
#
# VERSION IS A COMMIT, NOT A TAG, DELIBERATELY. Upstream stopped tagging long
# ago: the newest tag v0.10.6 is from 2014 and master is 593 commits ahead of
# it (last commit 2025-12-11). Tracking a tag would ship 12-year-old code that
# does not match the mod-ui we build. Bump this sha to move forward.
#
################################################################################

MOD_HOST_VERSION = f14a230bf48b42035406d2b2dca038efa4d2abca
MOD_HOST_SITE = $(call github,mod-audio,mod-host,$(MOD_HOST_VERSION))
MOD_HOST_LICENSE = GPL-3.0+
MOD_HOST_LICENSE_FILES = COPYING
MOD_HOST_DEPENDENCIES = host-pkgconf jack1 lilv readline fftw-single fftw-double

# MOD_DESKTOP / MODAPP are deliberately left unset. Setting either makes the
# Makefile link -ljackserver instead of -ljack, which is a jack2 build for the
# MOD Desktop application; we run jack1 with a standalone mod-host.
#
# CFLAGS and LDFLAGS go through the ENVIRONMENT, not the make command line.
# The Makefile builds them up with `+=`, and the compile rule relies on the -c
# it adds:
#
#   CFLAGS += -O3 -Wall -Wextra -c -std=gnu99 -fPIC -D_GNU_SOURCE -pthread
#
# A command-line assignment (make CFLAGS=...) overrides that entirely and the
# `+=` never happens, so -c is lost and gcc tries to *link* each object -
# which fails with a wall of undefined lilv references. Environment variables
# are only defaults, so `+=` still appends to them. CC is `?=` so it is safe
# either way, but keep it consistent.
#
# FFTW_THREADS_LIBS is emptied (see
# 0001-Makefile-make-the-fftw-threads-libraries-overridable.patch). Buildroot
# configures fftw --with-combined-threads whenever the toolchain lacks OpenMP,
# which folds fftw_init_threads/fftw_plan_with_nthreads into libfftw3 and
# libfftw3f and builds no libfftw3_threads at all. Linking -lfftw3_threads then
# fails even though the symbols are present.
#
# BUILT WITH DWARF, INSTALLED STRIPPED. -g is appended to CFLAGS and the
# Makefile's own link-time `-s` is suppressed with STRIP_LDFLAG="" (see
# 0002-Makefile-make-the-link-time-strip-overridable.patch), so
# output/build/mod-host-*/mod-host carries full symbols. Buildroot still strips
# the copy in target/ at target-finalize, so the image does not grow and the
# device ships the same stripped binary as before.
#
# This is the separate-debug-info arrangement, and it exists for a reason:
# mod-host SIGSEGV'd from a use-after-free between effects_remove() and the
# JACK process callback, and with a stripped build tree the only way to find
# the source line was to disassemble and match instruction patterns by hand.
#
# ADDRESSES MATCH BECAUSE STRIPPING DOES NOT MOVE CODE - the stripped target
# binary and the unstripped build-tree binary have identical PT_LOAD vaddrs, so
# `pc` and `lr` from a core taken on the device resolve directly against the
# build-tree copy with addr2line or gdb-multiarch. -g does not change code
# generation at -O3, so this is the same binary the device was running before.
#
# THE BUILD TREE IS NOT COMMITTED. Buildroot/build/ is gitignored and setup.sh
# recreates it from scratch - which throws the symbols away. Keep a copy of
# output/build/mod-host-*/mod-host somewhere durable alongside any core you are
# still holding, or the next core is unreadable again.
define MOD_HOST_BUILD_CMDS
	$(TARGET_MAKE_ENV) \
		CC="$(TARGET_CC)" \
		LD="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS) -g" \
		LDFLAGS="$(TARGET_LDFLAGS)" \
		FFTW_THREADS_LIBS="" \
		STRIP_LDFLAG="" \
		$(MAKE) -C $(@D)
endef

# Upstream's `install` target resolves the JACK internal-client directory with
# `pkg-config --variable=libdir jack`, which under a cross build can resolve
# into $(STAGING_DIR) and install outside the target. It also depends on
# install_man, and Buildroot strips man pages at target-finalize anyway. So
# install explicitly instead.
#
# The three .so are JACK internal clients: mod-host.so (the host itself as an
# internal client), fake-input.so and mod-monitor.so (used by mod-ui for
# monitoring and the tuner). Small, and installing them avoids a surprise when
# a mod-ui feature reaches for one.
define MOD_HOST_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/mod-host $(TARGET_DIR)/usr/bin/mod-host
	$(INSTALL) -d $(TARGET_DIR)/usr/lib/jack
	$(INSTALL) -m 0644 $(@D)/mod-host.so     $(TARGET_DIR)/usr/lib/jack/
	$(INSTALL) -m 0644 $(@D)/fake-input.so   $(TARGET_DIR)/usr/lib/jack/
	$(INSTALL) -m 0644 $(@D)/mod-monitor.so  $(TARGET_DIR)/usr/lib/jack/
endef

$(eval $(generic-package))
