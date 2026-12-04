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

include $(APPDIR)/Application.mk
