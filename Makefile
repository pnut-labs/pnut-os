############################################################################
# pnut-os/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

# The one entry point for building pnut-os:
#
#   make <target>         configure NuttX for the target, and build it
#   make <target> run     build, then run it (the simulator, QEMU)
#   make <target> flash   build, then write it to the device
#   make test             run the unit tests, on the computer
#   make gen              generate the interfaces' code from proto/
#   make <target> test    build, then run the tests inside it (sim)
#   make screens          keep the system UI's screens as its tests draw
#                         them (tests/screens), after looking at them
#   make style            check pnut-os's C code with NuttX's nxstyle
#   make ram-check        check pnut-os's statics in the device's internal
#                         RAM, in the last device build's map (#180);
#                         make <target> ram-check builds it first
#   make clean            remove the build
#
# A target is a directory in configs/: its target.mk names the board's
# configuration, and its fragment.config holds pnut-os's options, merged
# over the board's by tools/configure-target.sh.  target.mk may also give
# AFTER_BUILD, run once NuttX is built (a bootloader, say), and RUN, FLASH
# and TEST, the commands of make <target> run, flash and test.

ROOT    := $(CURDIR)
NUTTX   := $(ROOT)/nuttx
APPS    := $(ROOT)/apps
BUILD   := $(ROOT)/build
PYTHON  ?= python3
JOBS    ?= $(shell nproc 2> /dev/null || echo 1)

# nanopb, pinned (below), and the interfaces' code generated in build/gen

NANOPB_VERSION := 0.4.9.1
NANOPB_SHA256  := 882cd8473ad932b24787e676a808e4fb29c12e086d20bcbfbacc66c183094b5c
NANOPB_GH_SHA256 := 4575944a468718ef25f05eb01d994364650b581563089a9841986bb1e460eac3
NANOPB_TARBALL := $(BUILD)/dl/nanopb-$(NANOPB_VERSION).tar.gz
NANOPB         := $(BUILD)/nanopb-$(NANOPB_VERSION)
NANOPB_LINK    := $(APPS)/netutils/nanopb/nanopb
GEN            := $(BUILD)/gen
UIGEN          := $(BUILD)/ui

# minimp3 (RFC 0032), libpnut's MP3 decoder: one header, pinned to a
# commit and checked (below), in a directory named for it.  NuttX's build
# finds it through PNUT_MINIMP3 (src/lib), the unit tests through
# MINIMP3.

MINIMP3_COMMIT := 48e3a085f0e1a99446b34614e1e7f17f09dc2e82
MINIMP3_SHA256 := eb4b44812cfe77a358aa1820462cc877473a8d97206009ebecd18b60a123875a
MINIMP3_FILE   := $(BUILD)/dl/minimp3-$(MINIMP3_COMMIT).h
MINIMP3        := $(BUILD)/minimp3-$(MINIMP3_COMMIT)
export PNUT_MINIMP3 := $(MINIMP3)
PROTOS         := $(shell find proto tests/proto -name '*.proto' 2> /dev/null)

# pnut-os's files in /etc, laid over the board's (RFC 0010): etc/, with
# the target's settings' defaults compiled in (RFC 0025), staged in
# build/etc before each build.  NuttX's boards/Board.mk reads ETC_OVERLAY,
# from the environment here, so that every make of NuttX sees it, the
# build's and the flash's.

ETC                := $(BUILD)/etc
export ETC_OVERLAY := $(ETC)

# pnut-os's /usr (RFC 0010): a ROMFS image of build/usr/tree, staged
# before each build too, as build/usr/usr_romfs.c, which the system
# program compiles and mounts (CONFIG_PNUT_USR)

# NuttX builds with -j$(JOBS), unless make was given its own -j; decided
# in the recipe, since make 4.3 sets MAKEFLAGS only after parsing

NUTTXJOBS = $(if $(filter -j% --jobserver%,$(MAKEFLAGS)),,-j$(JOBS))

TARGETS := $(patsubst configs/%/target.mk,%,$(wildcard configs/*/target.mk))
GOALS   := $(filter $(TARGETS),$(MAKECMDGOALS))
TARGET  := $(firstword $(GOALS))

.DEFAULT_GOAL := help
.PHONY: help $(TARGETS) run flash test style ram-check clean submodules
.PHONY: external force
.PHONY: nanopb gen

ifneq ($(word 2,$(GOALS)),)
  $(error one target at a time: $(GOALS))
endif

ifneq ($(filter run flash,$(MAKECMDGOALS)),)
  ifeq ($(TARGET),)
    $(error name a target: make <target> run, make <target> flash; targets: $(TARGETS))
  endif
endif

ifneq ($(filter test,$(MAKECMDGOALS)),)
  ifneq ($(TARGET),)
    TARGETTEST := y
  endif
endif

help:
	@echo "make <target> [run|flash], make test, make style, make clean"
	@echo "targets: $(TARGETS)"

# A target: configure when the target changes or its files do, then build.
# The stamp in build/ is removed first, so a configuration that fails or is
# interrupted is made again the next time; .config is kept even then, so
# that NuttX can distclean it.

ifneq ($(TARGET),)
include configs/$(TARGET)/target.mk

ifneq ($(filter run,$(MAKECMDGOALS)),)
  ifeq ($(RUN),)
    $(error target $(TARGET) cannot be run)
  endif
endif

ifneq ($(filter flash,$(MAKECMDGOALS)),)
  ifeq ($(FLASH),)
    $(error target $(TARGET) has no device to flash)
  endif
endif

ifeq ($(TARGETTEST),y)
  ifeq ($(TEST),)
    $(error target $(TARGET) has no tests)
  endif
endif

ifneq ($(shell cat $(BUILD)/target 2> /dev/null),$(TARGET))
  RECONFIGURE := force
endif

# The nuttx submodule's commit at the last configuring: a move can bring
# options an old .config lacks (13.1.1's TASK_ARG_MAX, which limits.h
# needs), and NuttX's make does not configure again, so this does

NUTTX_COMMIT := $(shell git -C $(NUTTX) rev-parse HEAD 2> /dev/null)

ifneq ($(shell cat $(BUILD)/nuttx 2> /dev/null),$(NUTTX_COMMIT))
  RECONFIGURE := force
endif

# The board's own configuration, <board>:<config>, which a move of the
# nuttx submodule may change: configured afresh then too

BOARD_DEFCONFIG := $(wildcard $(NUTTX)/boards/*/*/$(firstword \
                     $(subst :, ,$(BOARD_CONFIG)))/configs/$(lastword \
                     $(subst :, ,$(BOARD_CONFIG)))/defconfig)

# Configuring runs nuttx-apps' distclean, which removes the nanopb link:
# it is made again here, after configuring, before building

# A target with the system UI needs its fonts and icons (UI_PYTHON)

ifneq ($(shell grep -s '^CONFIG_PNUT_UI=y' configs/$(TARGET)/fragment.config),)
  TARGET_UI := $(UIGEN)/.stamp
endif

# A target with the Radio app's library needs minimp3

ifneq ($(shell grep -s '^CONFIG_PNUT_APP_NETRADIO=y' configs/$(TARGET)/fragment.config),)
  TARGET_MP3 := $(MINIMP3)/minimp3.h
endif

# And one with Audio's streams

ifneq ($(shell grep -s '^CONFIG_PNUT_AUDIO_STREAM=y' configs/$(TARGET)/fragment.config),)
  TARGET_MP3 := $(MINIMP3)/minimp3.h
endif

$(TARGET): $(NUTTX)/.config $(GEN)/.stamp $(TARGET_UI) $(TARGET_MP3) | external
	$(nanopb_link)
	$(ROOT)/tools/stage-etc.sh $(ROOT) $(ETC) $(TARGET) $(PYTHON) $(GEN)
	$(ROOT)/tools/stage-usr.sh $(ROOT) $(BUILD)/usr $(TARGET) $(PYTHON)
	$(MAKE) -C $(NUTTX) $(NUTTXJOBS)
	$(AFTER_BUILD)

.PRECIOUS: $(NUTTX)/.config

$(NUTTX)/.config: configs/$(TARGET)/target.mk configs/$(TARGET)/fragment.config $(BOARD_DEFCONFIG) $(RECONFIGURE) | submodules external nanopb
	rm -f $(BUILD)/target $(BUILD)/nuttx
	mkdir -p $(ETC)
	PYTHON=$(PYTHON) $(ROOT)/tools/configure-target.sh \
	  $(NUTTX) $(BOARD_CONFIG) $(ROOT)/configs/$(TARGET)/fragment.config
	mkdir -p $(BUILD)
	echo $(TARGET) > $(BUILD)/target
	git -C $(NUTTX) rev-parse HEAD > $(BUILD)/nuttx

run: $(TARGET)
	$(RUN)

flash: $(TARGET)
	$(FLASH)

ifeq ($(TARGETTEST),y)
test: $(TARGET)
	$(TEST)
endif
endif

force:

# Checks before configuring

submodules:
	@status=$$(git -C $(ROOT) submodule status) || exit 1; \
	echo "$$status" | awk ' \
	  /^-/ { print "error: submodule " $$2 " is not checked out: git submodule update --init" > "/dev/stderr"; bad = 1 } \
	  /^U/ { print "error: submodule " $$2 " has a merge conflict" > "/dev/stderr"; bad = 1 } \
	  /^\+/ { print "warning: submodule " $$2 " is not at the commit pnut-os records: git submodule update" > "/dev/stderr" } \
	  END { exit bad }'

external: | submodules
	@if [ -e $(APPS)/external ] && [ ! -L $(APPS)/external ]; then \
	  echo "error: $(APPS)/external is not a link" >&2; exit 1; \
	fi
	@ln -sfn ../src $(APPS)/external

# nanopb (RFC 0023), pinned and checked, in a directory named for its
# version, so that a new version is fetched.  NuttX's build compiles it
# through nuttx-apps' package, which finds it at the link instead of
# downloading its own; the unit tests compile it from here; its generator
# runs on the computer.

define nanopb_link
	@if [ -e $(NANOPB_LINK) ] && [ ! -L $(NANOPB_LINK) ]; then \
	  echo "error: $(NANOPB_LINK) is nuttx-apps' own download: remove it" >&2; \
	  exit 1; \
	fi
	@ln -sfn $(NANOPB) $(NANOPB_LINK)
endef

nanopb: $(NANOPB)/pb.h | submodules
	$(nanopb_link)

# nanopb's server breaks HTTP/2 transfers off now and then ("stream not
# closed cleanly"), which failed CI jobs: HTTP/1.1, tried again on any
# error, for a minute at most.  When it is down (503 for hours,
# 2026-10-31) or its file fails the hash, the tag's archive from nanopb's
# GitHub is fetched instead: the same files, checked against their own
# hash.

NANOPB_CURL := curl -fsSL --http1.1 --retry 5 --retry-all-errors \
               --retry-delay 5 --retry-max-time 60 -o $(NANOPB_TARBALL)

$(NANOPB)/pb.h:
	rm -rf $(NANOPB) $(NANOPB).tmp
	mkdir -p $(BUILD)/dl $(NANOPB).tmp
	if $(NANOPB_CURL) https://jpa.kapsi.fi/nanopb/download/nanopb-$(NANOPB_VERSION).tar.gz && \
	   echo "$(NANOPB_SHA256)  $(NANOPB_TARBALL)" | sha256sum -c -; then :; \
	else \
	  echo "nanopb: trying GitHub's archive" >&2; \
	  $(NANOPB_CURL) https://github.com/nanopb/nanopb/archive/refs/tags/$(NANOPB_VERSION).tar.gz && \
	  echo "$(NANOPB_GH_SHA256)  $(NANOPB_TARBALL)" | sha256sum -c -; \
	fi
	tar xzf $(NANOPB_TARBALL) -C $(NANOPB).tmp --strip-components=1
	mv $(NANOPB).tmp $(NANOPB)

# LVGL (RFC 0019), for the system UI's tests on the computer: pinned and
# checked as nanopb is.  NuttX's build fetches its own copy through
# nuttx-apps' package, of the version its Kconfig names
# (CONFIG_LVGL_VERSION_*): the two must be the same.

LVGL_VERSION := 9.2.2
LVGL_SHA256  := 129b4e00e06639fa79d7e8a6cab3c1ecce2445b1a246652ccd34f22e7b17ad6f
LVGL_TARBALL := $(BUILD)/dl/lvgl-$(LVGL_VERSION).tar.gz
LVGL         := $(BUILD)/lvgl-$(LVGL_VERSION)

.PHONY: lvgl
lvgl: $(LVGL)/lvgl.h

$(LVGL)/lvgl.h:
	rm -rf $(LVGL) $(LVGL).tmp
	mkdir -p $(BUILD)/dl $(LVGL).tmp
	if ! echo "$(LVGL_SHA256)  $(LVGL_TARBALL)" | sha256sum -c - > /dev/null 2>&1; then \
	  curl -fsSL --http1.1 --retry 5 --retry-all-errors --retry-delay 5 \
	    --retry-max-time 60 -o $(LVGL_TARBALL) \
	    https://github.com/lvgl/lvgl/archive/refs/tags/v$(LVGL_VERSION).tar.gz && \
	  echo "$(LVGL_SHA256)  $(LVGL_TARBALL)" | sha256sum -c -; \
	fi
	tar xzf $(LVGL_TARBALL) -C $(LVGL).tmp --strip-components=1
	mv $(LVGL).tmp $(LVGL)

# minimp3 (RFC 0032), pinned and checked as nanopb is: its header from
# GitHub, or, when GitHub fails or its file fails the hash, jsDelivr's copy
# of the same commit, checked against the same hash.  CC0: its licence is
# in the header.

MINIMP3_CURL := curl -fsSL --http1.1 --retry 5 --retry-all-errors \
                --retry-delay 5 --retry-max-time 60 -o $(MINIMP3_FILE)

.PHONY: minimp3
minimp3: $(MINIMP3)/minimp3.h

$(MINIMP3)/minimp3.h:
	rm -rf $(MINIMP3) $(MINIMP3).tmp
	mkdir -p $(BUILD)/dl $(MINIMP3).tmp
	if echo "$(MINIMP3_SHA256)  $(MINIMP3_FILE)" | sha256sum -c - > /dev/null 2>&1; then :; \
	elif $(MINIMP3_CURL) https://raw.githubusercontent.com/lieff/minimp3/$(MINIMP3_COMMIT)/minimp3.h && \
	   echo "$(MINIMP3_SHA256)  $(MINIMP3_FILE)" | sha256sum -c -; then :; \
	else \
	  echo "minimp3: trying jsDelivr's copy" >&2; \
	  $(MINIMP3_CURL) https://cdn.jsdelivr.net/gh/lieff/minimp3@$(MINIMP3_COMMIT)/minimp3.h && \
	  echo "$(MINIMP3_SHA256)  $(MINIMP3_FILE)" | sha256sum -c -; \
	fi
	cp $(MINIMP3_FILE) $(MINIMP3).tmp/minimp3.h
	mv $(MINIMP3).tmp $(MINIMP3)

# The system UI's fonts and icons (RFC 0019), made in build/ui from
# src/ui/theme, never committed.  UI_PYTHON has the packages of
# tools/requirements.txt.  A font is name:file:size:characters, then
# tools/mkfont.py's options, each its --option: cell=UP/DOWN, the line's
# cell; fallback=FONT, what draws a character the font lacks, at run
# time; unhinted, an outline font drawn without hinting.  A file named
# with its extension (.bdf) is not a .ttf.

UI_PYTHON ?= $(PYTHON)
UI_THEME  := $(ROOT)/src/ui/theme

# The Pnut fonts, the owner's (the canvas's boards are drawn in them):
# Pnut Pixel, the text, at 13 px, regular and bold; Pnut Large at 16;
# Pnut Small at 10, the status bar's, labels' and headings'; the Numerals
# at 19, 32 and 55; big, Pnut Pixel Bold doubled.  Each line is the
# font's whole cell, which a label clips to: Pnut Pixel's ink, 13 up and
# 3 down, in 16 (its own ascender, 12, would cut the ring of Å and Ů and
# the accent of ĺ); Small's accented capitals, 11 up, in 13, its
# comma-below letters 1 px under it (mkfont.py prints them).

UI_FONTS  := pnut_text:PnutPixel-Regular:13:text:cell=13/3 \
             pnut_text_bold:PnutPixel-Bold:13:text:cell=13/3 \
             pnut_large:PnutLarge-Regular:16:text:cell=15/5 \
             pnut_large_bold:PnutLarge-Bold:16:text:cell=15/5 \
             pnut_small:PnutSmall:10:text:cell=11/2 \
             pnut_num_s:PnutNumerals-S:19:numerals:cell=16/3 \
             pnut_num_m:PnutNumerals-M:32:numerals:cell=28/4 \
             pnut_num_l:PnutNumerals-L:55:numerals:cell=48/7 \
             pnut_big:PnutPixel-Bold:26:text:cell=26/6

# The font packs (Settings › Font, theme.c): a pack's text and large are
# its own, regular and bold; Small, the Numerals and big are Pnut's in
# every pack.  What a pack's font lacks, the Pnut face of its role draws.
# DINish Condensed: the text at 13 px, large at 16.  UW ttyp0, drawn by
# hand: the text at 13 px, bold at 15; its large is Pnut Large.  A
# pack's text and bold are on Pnut Pixel's cell, 13 up and 3 down, and
# DINish's large on 16 up and 4 down, a line of 20 as Pnut Large's: a
# screen's lines are as high in every pack.  No glyph leaves these cells.
# DINish's bold at 13 px is drawn without hinting: FreeType's auto-hinter
# fills its n, u and m at that size.

UI_FONTS  += dinish_text:DINishCondensed-Regular:13:text:cell=13/3:fallback=g_ui_pnut_text \
             dinish_text_bold:DINishCondensed-Bold:13:text:cell=13/3:unhinted:fallback=g_ui_pnut_text_bold \
             dinish_large:DINishCondensed-Regular:16:text:cell=16/4:fallback=g_ui_pnut_large \
             dinish_large_bold:DINishCondensed-Bold:16:text:cell=16/4:fallback=g_ui_pnut_large_bold \
             ttyp0_text:ttyp0-13.bdf:13:text:cell=13/3:fallback=g_ui_pnut_text \
             ttyp0_text_bold:ttyp0-15b.bdf:15:text:cell=13/3:fallback=g_ui_pnut_text_bold

.PHONY: ui-assets
ui-assets: $(UIGEN)/.stamp

# The list of fonts and of the theme's files, rewritten only when it
# changes: a font added or resized, an icon removed, makes them again

UI_FILES := $(sort $(wildcard $(UI_THEME)/fonts/*.ttf $(UI_THEME)/fonts/*.bdf \
                               $(UI_THEME)/icons/*.svg))

$(BUILD)/ui-inputs: force
	@mkdir -p $(BUILD)
	@printf '%s\n' $(UI_FONTS) $(UI_FILES) > $@.new
	@if cmp -s $@.new $@; then rm $@.new; else mv $@.new $@; fi

$(UIGEN)/.stamp: $(UI_FILES) $(BUILD)/ui-inputs tools/mkfont.py \
                 tools/mkicons.py tools/requirements.txt
	rm -rf $(UIGEN)
	mkdir -p $(UIGEN)
	@for f in $(UI_FONTS); do \
	  set -- $$(echo $$f | tr : ' '); \
	  case $$2 in *.*) file=$$2 ;; *) file=$$2.ttf ;; esac; \
	  name=$$1 size=$$3 chars=$$4 opts=; shift 4; \
	  for o; do opts="$$opts --$$o"; done; \
	  $(UI_PYTHON) $(ROOT)/tools/mkfont.py $(UI_THEME)/fonts/$$file \
	    $$size g_ui_$$name $$chars $(UIGEN)/$$name.c $$opts \
	    > /dev/null || exit 1; \
	done
	$(UI_PYTHON) $(ROOT)/tools/mkicons.py $(UIGEN) $(UI_THEME)/icons/*.svg \
	  > /dev/null
	touch $@

# The interfaces' code (RFC 0023), made afresh in build/gen whenever a
# .proto file or the generator changes, or a .proto file comes or goes
# (the list of them changes); never committed

gen: $(GEN)/.stamp

$(BUILD)/protos: force
	@mkdir -p $(BUILD)
	@printf '%s\n' $(sort $(PROTOS)) > $@.new
	@if cmp -s $@.new $@; then rm $@.new; else mv $@.new $@; fi

$(GEN)/.stamp: $(PROTOS) $(BUILD)/protos tools/protoc-gen-pnut tools/generate.sh $(NANOPB)/pb.h
	$(ROOT)/tools/generate.sh $(ROOT) $(GEN) $(PYTHON) $(NANOPB)
	touch $@

# The unit tests: libpnut built for the computer, with cmocka; the system
# UI's with LVGL.  PART=ui runs the system UI's alone and compares the
# screens they draw; PART=rest the others, the tools' tests and the check
# of the translations: CI's two jobs.  Without it, all.

ifneq ($(TARGETTEST),y)
test: $(GEN)/.stamp $(LVGL)/lvgl.h $(UIGEN)/.stamp $(MINIMP3)/minimp3.h packs
	$(MAKE) -C tests/unit GEN=$(GEN) NANOPB=$(NANOPB) LVGL=$(LVGL) \
	  MINIMP3=$(MINIMP3) PACKS=$(PACKS) PART=$(PART)
ifneq ($(PART),rest)
	$(PYTHON) tools/screens.py check $(BUILD)/unit/screens tests/screens
endif
ifneq ($(PART),ui)
	$(PYTHON) -m unittest discover -s tests/tools -p 'test_*.py'
	@for d in $(I18N_DOMAINS); do for l in $(I18N_LANGS); do \
	  $(PYTHON) tools/i18n.py check po/$${d%%:*}/$$l.po \
	    $$(echo $${d#*:} | tr , ' ') || \
	    exit 1; \
	done; done
endif
endif

# Languages (RFC 0017, #88): English is the strings' own; each other
# language's catalogues are po/<domain>/<language>.po, a domain's from its
# sources (the paths after the colon, comma-separated: Messages' service
# shares its app's; what Messages and Phone both say, I18N_COMMON, is in
# both apps').  `make po` writes in the strings marked since; `make packs`
# builds the packs, build/packs/<language>/ (its name, and
# LC_MESSAGES/<domain>.mo), copied into the device's slot from outside.

I18N_COMMON  := src/apps/common/nodepage.c,src/apps/common/words.c
I18N_DOMAINS := pnut-ui:src/ui \
                org.pnut.messages:src/apps/messages,src/data/messages.c,$(I18N_COMMON) \
                org.pnut.phone:src/apps/phone,src/data/contacts_notify.c,$(I18N_COMMON) \
                org.pnut.calendar:src/apps/calendar \
                org.pnut.clock:src/apps/clock,src/system/alarms_post.c \
                org.pnut.notes:src/apps/notes \
                org.pnut.files:src/apps/files
I18N_DOMAINS += pnut:src/lib/daynames.c,src/lib/units.c
I18N_DOMAINS += org.pnut.reminders:src/apps/reminders
I18N_DOMAINS += org.pnut.calculator:src/apps/calculator
I18N_DOMAINS += org.pnut.netradio:src/apps/netradio
I18N_DOMAINS += org.pnut.twofold:src/apps/twofold
I18N_DOMAINS += org.pnut.weather:src/apps/weather
I18N_DOMAINS += org.pnut.chess:src/apps/chess
I18N_LANGS   := $(shell sed -n 's/^\([a-zA-Z_]*\) .*/\1/p' po/languages)
PACKS        := $(BUILD)/packs

.PHONY: po packs
po:
	@for d in $(I18N_DOMAINS); do for l in $(I18N_LANGS); do \
	  mkdir -p po/$${d%%:*}; \
	  $(PYTHON) tools/i18n.py update po/$${d%%:*}/$$l.po \
	    $$(echo $${d#*:} | tr , ' ') || \
	    exit 1; \
	done; done

packs:
	@for l in $(I18N_LANGS); do \
	  mkdir -p $(PACKS)/$$l/LC_MESSAGES; \
	  sed -n "s/^$$l //p" po/languages > $(PACKS)/$$l/name; \
	  for d in $(I18N_DOMAINS); do \
	    $(PYTHON) tools/i18n.py compile po/$${d%%:*}/$$l.po \
	      $(PACKS)/$$l/LC_MESSAGES/$${d%%:*}.mo || exit 1; \
	  done; \
	done

# The system UI's screens as its tests draw them, kept as the images in
# tests/screens that `make test` compares them with: after looking at them

.PHONY: screens
screens: $(GEN)/.stamp $(LVGL)/lvgl.h $(UIGEN)/.stamp $(MINIMP3)/minimp3.h packs
	$(MAKE) -C tests/unit GEN=$(GEN) NANOPB=$(NANOPB) LVGL=$(LVGL) \
	  MINIMP3=$(MINIMP3) PACKS=$(PACKS) screens
	$(PYTHON) tools/screens.py update $(BUILD)/unit/screens tests/screens

# Style: NuttX's nxstyle on every C file of pnut-os, submodules apart

style: submodules
	$(MAKE) -C $(NUTTX)/tools -f Makefile.host nxstyle
	@status=0; \
	for f in $$(git -C $(ROOT) ls-files --cached --others --exclude-standard -- '*.c' '*.h'); do \
	  $(NUTTX)/tools/nxstyle $(ROOT)/$$f || status=1; \
	done; \
	exit $$status

# pnut-os's statics in the device's internal RAM (#180): in a flat build
# every program's .bss and .data stay there, out of the kernel's heap.
# From the build's map, no object of src/ more than 1024 bytes of them.

ram-check: $(TARGET)
	$(PYTHON) $(ROOT)/tools/ram_statics.py $(NUTTX)/nuttx.map $(ROOT)

clean:
	@if [ -f $(NUTTX)/.config ]; then $(MAKE) -C $(NUTTX) distclean; fi
	rm -rf $(BUILD)
