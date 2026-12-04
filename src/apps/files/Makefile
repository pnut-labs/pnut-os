############################################################################
# pnut-os/src/apps/files/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Files app (RFC 0037): pnut_filesapp, the service org.pnut.files

PROGNAME  = pnut_filesapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_FILES_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_FILES)

MAINSRC   = main.c
CSRCS     = filesapp.c filelist.c fileops.c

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
