############################################################################
# pnut-os/src/lib/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# libpnut, built into nuttx-apps' library with the programs

CSRCS  = client.c clock.c conn.c language.c log.c loop.c module.c msg.c
CSRCS += pool.c
CSRCS += ready.c service.c timer.c topic.c tz.c tz_zones.c worker.c
CSRCS += daynames.c

# A client of plain HTTP, for worker threads (pnut/http.h)

ifeq ($(CONFIG_NET_TCP)$(CONFIG_LIBC_NETDB),yy)
CSRCS += http.c
endif

# The interfaces' generated code (proto/pnut), once for every program that
# serves or calls them, which needs nanopb; the top-level Makefile
# generates it into build/gen.  The tests' interfaces, in pnut/test/, are
# the tests' own.

ifneq ($(CONFIG_NETUTILS_NANOPB),)
GENDIR  = $(realpath $(APPDIR)/external)/../build/gen

CSRCS  += $(wildcard $(GENDIR)/pnut/*.c)

# Typed settings (RFC 0025), on the Settings interface's code

CSRCS  += settings_cache.c

CFLAGS += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb
endif

include $(APPDIR)/Application.mk
