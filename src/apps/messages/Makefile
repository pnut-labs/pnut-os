############################################################################
# pnut-os/src/apps/messages/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Messages app (RFC 0037): pnut_msgapp, the service org.pnut.messages

PROGNAME  = pnut_msgapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_MESSAGES_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_MESSAGES)

MAINSRC   = main.c
CSRCS     = msgapp.c sms.c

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
