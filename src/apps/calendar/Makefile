############################################################################
# pnut-os/src/apps/calendar/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Calendar app (RFC 0037): pnut_calapp, the service org.pnut.calendar

PROGNAME  = pnut_calapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_CALENDAR_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_CALENDAR)

MAINSRC   = main.c
CSRCS     = calapp.c caledit.c calwords.c calalert.c calrepeat.c
CSRCS    += calstore.c calmonth.c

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
