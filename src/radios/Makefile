############################################################################
# pnut-os/src/radios/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = pnut_radios
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_RADIOS_STACKSIZE)
MODULE    = $(CONFIG_PNUT_RADIOS)

MAINSRC   = main.c
CSRCS     = packetradio.c rules.c

# The LoRa radio: the device's; the simulator's stand-in in the simulator,
# and there alone

ifneq ($(CONFIG_PNUT_RADIOS_SIM),)
CSRCS    += sim_air.c sim_radio.c
else
CSRCS    += device.c
endif

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
