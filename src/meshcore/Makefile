############################################################################
# pnut-os/src/meshcore/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The MeshCore provider, pnut_meshcore (RFC 0039): every source of this
# folder

PROGNAME  = pnut_meshcore
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_MESHCORE_STACKSIZE)
MODULE    = $(CONFIG_PNUT_MESHCORE)

MAINSRC   = main.c
CSRCS     = $(filter-out $(MAINSRC),$(wildcard *.c))

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
