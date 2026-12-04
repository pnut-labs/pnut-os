############################################################################
# pnut-os/src/apps/notes/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Notes app (RFC 0037): pnut_notesapp, the service org.pnut.notes

PROGNAME  = pnut_notesapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_NOTES_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_NOTES)

MAINSRC   = main.c
CSRCS     = notesapp.c notestore.c

# The apps' common files (the Editor's text), which have no program of
# their own

COMMON    = $(realpath $(APPDIR)/external)/apps/common
VPATH    += :$(COMMON)
DEPPATH  += --dep-path $(COMMON)
CSRCS    += edtext.c
CFLAGS   += ${INCDIR_PREFIX}$(COMMON)

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
