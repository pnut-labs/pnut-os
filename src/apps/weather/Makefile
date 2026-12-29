############################################################################
# pnut-os/src/apps/weather/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# The Weather app (RFC 0037): pnut_weather, the service org.pnut.weather

PROGNAME  = pnut_weather
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_WEATHER_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_WEATHER)

# Its screens and events; the forecast's record, its files, the places and
# settings; the service it comes from; what it says, in words

MAINSRC   = main.c
CSRCS     = weatherapp.c weatherapp_show.c weatherapp_now.c
CSRCS    += weather.c weather_store.c weather_prefs.c
CSRCS    += weather_fetch.c weather_source.c weather_openmeteo.c
CSRCS    += weather_rules.c weather_words.c

# The apps' common files (dates, the permissions), which have no program
# of their own

COMMON    = $(realpath $(APPDIR)/external)/apps/common
VPATH    += :$(COMMON)
DEPPATH  += --dep-path $(COMMON)
CSRCS    += appperm.c dates.c
CFLAGS   += ${INCDIR_PREFIX}$(COMMON)

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
