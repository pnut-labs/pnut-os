############################################################################
# pnut-os/src/apps/reminders/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Reminders app (RFC 0037): pnut_remapp, the service
# org.pnut.reminders

PROGNAME  = pnut_remapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_REMINDERS_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_REMINDERS)

MAINSRC   = main.c
CSRCS     = remapp.c remedit.c remsync.c remwords.c remalert.c
CSRCS    += remstore.c remlists.c remparse.c

# The apps' common files (dates, the journal), which have no program of
# their own

COMMON    = $(realpath $(APPDIR)/external)/apps/common
VPATH    += :$(COMMON)
DEPPATH  += --dep-path $(COMMON)
CSRCS    += dates.c journal.c
CFLAGS   += ${INCDIR_PREFIX}$(COMMON)

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
