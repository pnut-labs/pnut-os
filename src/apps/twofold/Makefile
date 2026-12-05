############################################################################
# pnut-os/src/apps/twofold/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Twofold app (RFC 0037): pnut_twofold, the service org.pnut.twofold

PROGNAME  = pnut_twofold
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_TWOFOLD_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_TWOFOLD)

MAINSRC   = main.c
CSRCS     = foldapp.c fold.c

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
