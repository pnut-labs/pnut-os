############################################################################
# pnut-os/src/media/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = pnut_media
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_MEDIA_STACKSIZE)
MODULE    = $(CONFIG_PNUT_MEDIA)

MAINSRC   = main.c
CSRCS     = haptics.c motor.c

ifeq ($(CONFIG_PNUT_AUDIO),y)
CSRCS    += audio.c mixer.c output.c wav.c
endif

ifeq ($(CONFIG_PNUT_AUDIO_STREAM),y)
CSRCS    += stream.c
endif

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
