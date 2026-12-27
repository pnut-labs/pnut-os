############################################################################
# pnut-os/src/apps/netradio/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Radio app's library, built into nuttx-apps' library: the directory's
# client (its MP3 decoder is libpnut's, pnut/mp3.h, and its JSON reader
# libpnut's, pnut/json.h)

CSRCS     = netradio_dir.c

# The Radio app (RFC 0037): pnut_netradio, the service org.pnut.netradio,
# on the library above

ifneq ($(CONFIG_PNUT_APP_NETRADIO_UI),)
PROGNAME  = pnut_netradio
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_NETRADIO_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_NETRADIO_UI)

MAINSRC   = main.c
CSRCS    += netradio_app.c netradio_show.c netradio_name.c netradio_store.c

# The apps' common files (a permission asked), which have no program of
# their own

COMMON    = $(realpath $(APPDIR)/external)/apps/common
VPATH    += :$(COMMON)
DEPPATH  += --dep-path $(COMMON)
CSRCS    += appperm.c
CFLAGS   += ${INCDIR_PREFIX}$(COMMON)

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb
endif

include $(APPDIR)/Application.mk
