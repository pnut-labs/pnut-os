############################################################################
# pnut-os/src/mesh/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The mesh program, pnut_mesh (RFC 0039): every source of this folder

PROGNAME  = pnut_mesh
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_MESH_STACKSIZE)
MODULE    = $(CONFIG_PNUT_MESH)

MAINSRC   = main.c
CSRCS     = $(filter-out $(MAINSRC),$(wildcard *.c))

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
