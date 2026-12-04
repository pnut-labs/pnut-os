############################################################################
# pnut-os/src/apps/netradio/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Radio app's library, built into nuttx-apps' library: the directory's
# client and the MP3 decoder

CSRCS     = netradio_dir.c netradio_json.c netradio_mp3.c

# minimp3, which the top-level Makefile fetches (make minimp3) and names
# (PNUT_MINIMP3); found in the build otherwise, for a make of NuttX alone

PNUT_MINIMP3 ?= $(firstword $(wildcard $(realpath $(APPDIR)/external)/../build/minimp3-*))

CFLAGS   += ${INCDIR_PREFIX}$(PNUT_MINIMP3)

# The decoder at -O2, not the build's -Os: it runs for every frame

netradio_mp3.c_CFLAGS += -O2

# The Radio app (RFC 0037): pnut_netradio, the service org.pnut.netradio,
# on the library above

ifneq ($(CONFIG_PNUT_APP_NETRADIO_UI),)
PROGNAME  = pnut_netradio
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_NETRADIO_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_NETRADIO_UI)

MAINSRC   = main.c
CSRCS    += netradio_app.c netradio_show.c netradio_name.c netradio_store.c

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb
endif

include $(APPDIR)/Application.mk
