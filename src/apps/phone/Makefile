############################################################################
# pnut-os/src/apps/phone/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Phone and Contacts app (RFC 0037, RFC 0038): pnut_phoneapp, the
# service org.pnut.phone

PROGNAME  = pnut_phoneapp
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_PHONE_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_PHONE)

MAINSRC   = main.c
CSRCS     = phoneapp.c phone_contacts.c phone_edit.c phone_recent.c
CSRCS    += phone_words.c phone_dial.c phone_node.c

# The apps' common files (the Editor's text, people's names and numbers, a
# LoRa node's key), which have no program of their own

COMMON    = $(realpath $(APPDIR)/external)/apps/common
VPATH    += :$(COMMON)
DEPPATH  += --dep-path $(COMMON)
CSRCS    += edtext.c nodepage.c words.c
CFLAGS   += ${INCDIR_PREFIX}$(COMMON)

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
