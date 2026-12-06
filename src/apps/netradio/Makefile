############################################################################
# pnut-os/src/apps/netradio/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Radio app's library, built into nuttx-apps' library: the directory's
# client (its MP3 decoder is libpnut's, pnut/mp3.h)

CSRCS     = netradio_dir.c netradio_json.c

include $(APPDIR)/Application.mk
