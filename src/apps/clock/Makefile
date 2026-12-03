############################################################################
# pnut-os/src/apps/clock/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Clock app (RFC 0037): pnut_clockapp, the service org.pnut.clock

PROGNAME  = pnut_clockapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_CLOCK_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_CLOCK)

MAINSRC   = main.c
CSRCS     = clockapp.c clock_alarms.c clock_watch.c clock_words.c
CSRCS    += clock_timer.c

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
