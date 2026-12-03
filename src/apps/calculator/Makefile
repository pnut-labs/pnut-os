############################################################################
# pnut-os/src/apps/calculator/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Calculator app (RFC 0037): pnut_calcapp, the service
# org.pnut.calculator

PROGNAME  = pnut_calcapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_CALCULATOR_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_CALCULATOR)

MAINSRC   = main.c
CSRCS     = calcapp.c calc.c

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
