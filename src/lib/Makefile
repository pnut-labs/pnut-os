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
CSRCS += daynames.c file.c units.c

# LoRa nodes' ids (pnut/node.h); names that can be read (pnut/name.h)

CSRCS += node.c name.c

# A reader of JSON, fed as a reply comes (pnut/json.h)

CSRCS += json.c

# A text counted as SMS (pnut/sms.h)

CSRCS += sms.c

# A client of plain HTTP, for worker threads (pnut/http.h), and the fetch
# helper on it, for native apps (pnut/fetch.h)

ifeq ($(CONFIG_NET_TCP)$(CONFIG_LIBC_NETDB),yy)
CSRCS += http.c fetch.c
endif

# Cryptography (pnut/crypto.h) and sealed key files (pnut/keyfile.h), on
# nuttx-apps' libsodium and Mbed TLS, whose headers their Make.defs name.
# The linker drops the functions that no program calls.

ifneq ($(CONFIG_PNUT_LIB_CRYPTO),)
CSRCS += crypto.c keyfile.c
endif

# An MP3 decoder (pnut/mp3.h): minimp3, which the top-level Makefile
# fetches (make minimp3) and names (PNUT_MINIMP3); found in the build
# otherwise, for a make of NuttX alone.  At -O2, not the build's -Os: it
# runs for every frame.

ifneq ($(CONFIG_PNUT_LIB_MP3),)
CSRCS += mp3.c

PNUT_MINIMP3 ?= $(firstword $(wildcard $(realpath $(APPDIR)/external)/../build/minimp3-*))

CFLAGS += ${INCDIR_PREFIX}$(PNUT_MINIMP3)
mp3.c_CFLAGS += -O2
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
