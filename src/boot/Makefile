############################################################################
# pnut-os/src/boot/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = pnut_boot
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_BOOT_STACKSIZE)
MODULE    = $(CONFIG_PNUT_BOOT)

MAINSRC   = main.c
CSRCS     = boot.c

include $(APPDIR)/Application.mk
