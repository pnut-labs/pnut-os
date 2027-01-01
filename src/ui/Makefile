############################################################################
# pnut-os/src/ui/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = pnut_ui
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_UI_STACKSIZE)
MODULE    = $(CONFIG_PNUT_UI)

MAINSRC   = main.c
CSRCS     = apps.c blocks.c describe.c display.c fb.c glue.c input.c text.c
CSRCS    += input_dev.c keymap.c page.c redraw.c status.c theme.c ui.c
CSRCS    += list.c notif.c perm.c question.c setting.c wifilist.c
CSRCS    += app.c applist.c host.c manifest.c
CSRCS    += tpl_busy.c tpl_conversation.c tpl_detail.c tpl_empty.c
CSRCS    += tpl_choice.c tpl_form.c tpl_list.c tpl_number.c tpl_pick.c
CSRCS    += tpl_editor.c
CSRCS    += tpl_readout.c
CSRCS    += scr_cell.c scr_home.c scr_join.c scr_menu.c scr_settings.c
CSRCS    += scr_font.c scr_language.c scr_notif.c scr_notif_set.c scr_opening.c
CSRCS    += scr_pin.c scr_shake.c scr_unavailable.c scr_wifi.c
CSRCS    += callscr.c full.c ring.c tpl_month.c
CSRCS    += tpl_grid.c
CSRCS    += chart.c
CSRCS    += pictures.c squares.c tpl_board.c

# The interfaces' code, and the fonts and icons, which the top-level
# Makefile makes in build/gen and build/ui

BUILDDIR  = $(realpath $(APPDIR)/external)/../build
CSRCS    += $(wildcard $(BUILDDIR)/ui/*.c)

CFLAGS   += ${INCDIR_PREFIX}$(BUILDDIR)/gen
CFLAGS   += ${INCDIR_PREFIX}$(BUILDDIR)/ui
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb

include $(APPDIR)/Application.mk
