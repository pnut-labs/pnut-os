############################################################################
# pnut-os/src/commands/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The shell's commands (RFC 0012)

PROGNAME  = settings telephony messages logs wifi haptics audio alarm notify
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_COMMANDS_STACKSIZE)
MODULE    = $(CONFIG_PNUT_COMMANDS)

MAINSRC   = settings.c telephony.c messages.c logs.c wifi.c haptics.c
MAINSRC  += audio.c
MAINSRC  += alarm.c
MAINSRC  += notify.c

# The wall clock, read and set (RFC 0028)

PROGNAME += clock
MAINSRC  += clock.c

# The computers adb lets in, while adbd keeps the keys offered (RFC 0012)

ifneq ($(CONFIG_ADBD_AUTH_PUBKEY),)
PROGNAME += adbkeys
MAINSRC  += adbkeys.c
endif

# The LoRa radio, with the radios program (RFC 0034)

ifneq ($(CONFIG_PNUT_RADIOS),)
PROGNAME += radio
MAINSRC  += radio.c
endif

# Where the device is, with the sensors program (RFC 0035)

ifneq ($(CONFIG_PNUT_SENSORS),)
PROGNAME += location
MAINSRC  += location.c
endif

# What the motion sensors tell (RFC 0036)

ifneq ($(CONFIG_PNUT_MOTION),)
PROGNAME += motion
MAINSRC  += motion.c
endif

# The address book and the call history, with the data program (RFC 0038)

ifneq ($(CONFIG_PNUT_DATA),)
PROGNAME += contacts
MAINSRC  += contacts.c
endif

# The LoRa mesh, with the mesh program (RFC 0039)

ifneq ($(CONFIG_PNUT_MESH),)
PROGNAME += mesh
MAINSRC  += mesh.c
endif

# The Radio app's network and decoder measured, with its library

ifneq ($(CONFIG_PNUT_APP_NETRADIO),)
PROGNAME += radiobench
MAINSRC  += radiobench.c
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/external/apps/netradio
endif

# Chess's engine measured, with its library

ifneq ($(CONFIG_PNUT_APP_CHESS),)
PROGNAME += chessbench
MAINSRC  += chessbench.c
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/external/apps/chess
endif

# Keys pressed and the screen read back, with the system UI (RFC 0027)

ifneq ($(CONFIG_PNUT_UI),)
PROGNAME += keys screen uidemo
MAINSRC  += keys.c screen.c uidemo.c
endif

# The interfaces' code, which libpnut compiles

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen

CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
