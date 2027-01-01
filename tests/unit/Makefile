############################################################################
# pnut-os/tests/unit/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

# The unit tests: libpnut, and the system, telephony and data programs'
# modules, built for the computer, tested with cmocka (RFC 0022).
# `make test` at the top runs them.
#
# CMOCKA_CFLAGS and CMOCKA_LIBS name cmocka where the compiler does not
# find it by itself.

ROOT   := $(abspath ../..)
LIB    := $(ROOT)/src/lib
SYSTEM := $(ROOT)/src/system
TELEPHONY := $(ROOT)/src/telephony
DATA   := $(ROOT)/src/data
NETWORK := $(ROOT)/src/network
MEDIA  := $(ROOT)/src/media
RADIOS := $(ROOT)/src/radios
SENSORS := $(ROOT)/src/sensors
MESH   := $(ROOT)/src/mesh
MESHCORE := $(ROOT)/src/meshcore
APPS_SRC := $(ROOT)/src/apps
BOOT   := $(ROOT)/src/boot
BUILD  := $(ROOT)/build/unit

# The interfaces' code and nanopb: the top-level Makefile names them
# (make test)

GEN    ?= $(ROOT)/build/gen
NANOPB ?= $(firstword $(wildcard $(ROOT)/build/nanopb-*))

# minimp3, which libpnut's MP3 decoder includes: the top-level Makefile
# fetches it (make minimp3) and names it (make test)

MINIMP3 ?= $(firstword $(wildcard $(ROOT)/build/minimp3-*))

CMOCKA_CFLAGS ?=
CMOCKA_LIBS   ?= -lcmocka

CFLAGS  := -std=gnu11 -O1 -g -Wall -Werror -I$(LIB)/include -I$(LIB)
CFLAGS  += -I$(SYSTEM) -I$(TELEPHONY) -I$(DATA) -I$(NETWORK) -I$(MEDIA)
CFLAGS  += -I$(RADIOS) -I$(SENSORS) -I$(APPS_SRC)/messages -I$(BOOT)
CFLAGS  += -I$(MESH) -I$(MESHCORE)
CFLAGS  += -I$(GEN) -I$(NANOPB) -I$(MINIMP3) $(CMOCKA_CFLAGS)

# Time's NTP, which the host's network can serve the tests

CFLAGS  += -DCONFIG_PNUT_TIME_NTP=1

# Audio's streams, which a server of the tests' serves on 127.0.0.1

CFLAGS  += -DCONFIG_PNUT_AUDIO_STREAM=1

# The files the system ships (etc), which tests read as they are

CFLAGS  += -DETC_DIR=\"$(ROOT)/etc\"

# Test vectors read from files (vectors/), each folder with its README

CFLAGS  += -DVECTORS_DIR=\"$(CURDIR)/vectors\"

# The native apps' headers, each app's folder

CFLAGS  += $(patsubst %/,-I%,$(wildcard $(APPS_SRC)/*/))

# Settings' secrets and libpnut's cryptography: libsodium (libsodium-dev),
# as on the targets; and AES, Mbed TLS (libmbedtls-dev), which pkg-config
# finds.  MBEDTLS_CFLAGS and MBEDTLS_LIBS name it where it does not.

MBEDTLS_CFLAGS ?= $(shell pkg-config --cflags mbedcrypto 2> /dev/null)
MBEDTLS_LIBS   ?= $(or $(shell pkg-config --libs mbedcrypto 2> /dev/null), \
                       -lmbedcrypto)

CFLAGS  += $(MBEDTLS_CFLAGS)
LDLIBS  := $(CMOCKA_LIBS) -lsodium $(MBEDTLS_LIBS) -lpthread

# The tests' clock (fake_clock.c): the computer's monotonic clock, less
# the time a busy computer did not let the test run, so that a test's
# steps and the timers of the code it drives keep the order they have on
# an idle computer.  Every test but test_uc8253 links it, compiled once,
# with the linker's --wrap of the calls it takes over; a test that must
# see the computer's clock as it is sets CLOCK_LIBS empty for itself
# ($(BUILD)/test_<name>: CLOCK_LIBS :=).

CLOCK_OBJ  := $(BUILD)/obj/fake_clock.o
CLOCK_WRAP := clock_gettime epoll_wait timerfd_settime poll ppoll select \
              pselect nanosleep clock_nanosleep usleep sleep \
              pthread_cond_init pthread_cond_destroy pthread_cond_timedwait
CLOCK_LIBS := $(CLOCK_OBJ) $(foreach f,$(CLOCK_WRAP),-Wl,--wrap=$(f))

# libpnut, the programs' modules, the interfaces' generated code
# (make gen) and nanopb

SRCS    := $(wildcard $(LIB)/*.c) $(wildcard $(NANOPB)/pb_*.c)
SRCS    += $(shell find $(GEN) -name '*.c' 2> /dev/null)
SRCS    += $(filter-out %/main.c,$(wildcard $(SYSTEM)/*.c))
SRCS    += $(filter-out %/main.c,$(wildcard $(TELEPHONY)/*.c))
SRCS    += $(filter-out %/main.c,$(wildcard $(DATA)/*.c))

# The network program's Wi-Fi; its radio is NuttX's driver: the tests
# give a fake

SRCS    += $(NETWORK)/network.c $(NETWORK)/wifi.c

# The media program's Haptics and Audio; the motor is NuttX's
# force-feedback driver and the speaker its audio driver: the tests give
# fakes

SRCS    += $(MEDIA)/haptics.c $(MEDIA)/audio.c $(MEDIA)/mixer.c
SRCS    += $(MEDIA)/wav.c
SRCS    += $(MEDIA)/stream.c

# The radios program's Radio; its LoRa radio is NuttX's SX126x driver:
# the tests give a fake, or the simulator's (sim_radio.c), whose air is a
# file

SRCS    += $(RADIOS)/packetradio.c $(RADIOS)/rules.c
SRCS    += $(RADIOS)/sim_air.c $(RADIOS)/sim_radio.c

# The sensors program's Location, whose receiver speaks UBX through
# NuttX's GNSS driver, and Motion, whose hub is NuttX's BHI260AP driver:
# the tests give fakes

SRCS    += $(SENSORS)/location.c $(SENSORS)/ubx.c $(SENSORS)/motion.c

# The mesh layer and the MeshCore provider (RFC 0039), each a program of
# its own

SRCS    += $(filter-out %/main.c,$(wildcard $(MESH)/*.c $(MESHCORE)/*.c))

# The native apps' logic (RFC 0037), each app a program of its own

SRCS    += $(filter-out %/main.c,$(wildcard $(APPS_SRC)/*/*.c))

# The boot program's picture, read and drawn into a frame; its screen is
# NuttX's framebuffer: the tests give a frame in memory

SRCS    += $(BOOT)/boot.c
HDRS    := $(wildcard $(LIB)/*.h $(LIB)/include/pnut/*.h $(SYSTEM)/*.h)
HDRS    += $(wildcard $(TELEPHONY)/*.h $(DATA)/*.h $(NETWORK)/*.h)
HDRS    += $(wildcard $(MEDIA)/*.h $(RADIOS)/*.h $(SENSORS)/*.h)
HDRS    += $(wildcard $(MESH)/*.h $(MESHCORE)/*.h)
HDRS    += $(wildcard $(BOOT)/*.h)
HDRS    += $(wildcard $(APPS_SRC)/*/*.h) $(wildcard $(MINIMP3)/minimp3.h)
HDRS    += $(shell find $(GEN) -name '*.h' 2> /dev/null)
TESTS   := $(patsubst %.c,$(BUILD)/%,$(wildcard test_*.c))

# test_ipc once more, with the smallest send buffer (its rule, below)

TESTS   += $(BUILD)/test_ipc_small

# test_uc8253 needs the nuttx submodule's driver (its rule, below): left
# out here, before run and screens name TESTS, where it is not checked out

UC8253  := $(wildcard $(ROOT)/nuttx/drivers/lcd/uc8253.c)

ifeq ($(UC8253),)
TESTS   := $(filter-out $(BUILD)/test_uc8253,$(TESTS))
endif

# A part of them, for CI's two jobs side by side: PART=ui, the system
# UI's; PART=rest, all others; without it, all

ifeq ($(PART),ui)
TESTS   := $(filter $(BUILD)/test_ui_%,$(TESTS))
else ifeq ($(PART),rest)
TESTS   := $(filter-out $(BUILD)/test_ui_%,$(TESTS))
else ifneq ($(PART),)
$(error PART is ui, rest or nothing, not "$(PART)")
endif

# The system UI's tests (test_ui_*): its files but those of the device
# alone, the fonts and icons made for it (build/ui), and LVGL, built once
# into a library from lv_conf.h here, which follows the LVGL options of
# configs/tdeck-max/fragment.config.  The top-level Makefile names LVGL
# (make test).

LVGL    ?= $(firstword $(wildcard $(ROOT)/build/lvgl-*))
UI      := $(ROOT)/src/ui
UIGEN   := $(ROOT)/build/ui
UI_SRCS := $(filter-out %/main.c %/fb.c %/input_dev.c,$(wildcard $(UI)/*.c))
UI_SRCS += $(wildcard $(UIGEN)/*.c)
UI_HDRS := $(wildcard $(UI)/*.h $(UIGEN)/*.h) lv_conf.h fake_app.h
UI_HDRS += fake_charts.h fake_games.h fake_board.h

LVGL_CFLAGS := -std=gnu11 -O1 -g -DLV_CONF_INCLUDE_SIMPLE -I$(CURDIR)
LVGL_CFLAGS += -I$(LVGL) -I$(BUILD)/inc
LVGL_NAME   := $(notdir $(LVGL))
LVGL_SRCS   := $(shell find $(LVGL)/src -name '*.c' 2> /dev/null)
LVGL_OBJS   := $(patsubst $(LVGL)/%.c,$(BUILD)/$(LVGL_NAME)/%.o,$(LVGL_SRCS))
LVGL_LIB    := $(BUILD)/lib$(LVGL_NAME).a

.PHONY: run screens

# The screens' tests write the screens they draw to $(BUILD)/screens,
# made afresh each run

SCREEN_TESTS := $(BUILD)/test_ui_screens $(BUILD)/test_ui_wifi \
                $(BUILD)/test_ui_app $(BUILD)/test_ui_life \
                $(BUILD)/test_ui_conv $(BUILD)/test_ui_lang \
                $(BUILD)/test_ui_langs $(BUILD)/test_ui_form \
                $(BUILD)/test_ui_cell $(BUILD)/test_ui_pin \
                $(BUILD)/test_ui_notify $(BUILD)/test_ui_centre \
                $(BUILD)/test_ui_notif_set \
                $(BUILD)/test_ui_editor \
                $(BUILD)/test_ui_phone \
                $(BUILD)/test_ui_calendar \
                $(BUILD)/test_ui_clock \
                $(BUILD)/test_ui_notes \
                $(BUILD)/test_ui_files \
                $(BUILD)/test_ui_messages
SCREEN_TESTS += $(BUILD)/test_ui_readout
SCREEN_TESTS += $(BUILD)/test_ui_ring $(BUILD)/test_ui_month
SCREEN_TESTS += $(BUILD)/test_ui_callscr
SCREEN_TESTS += $(BUILD)/test_ui_rowact
SCREEN_TESTS += $(BUILD)/test_ui_views
SCREEN_TESTS += $(BUILD)/test_ui_reminders
SCREEN_TESTS += $(BUILD)/test_ui_calc
SCREEN_TESTS += $(BUILD)/test_ui_radio
SCREEN_TESTS += $(BUILD)/test_ui_grid $(BUILD)/test_ui_level
SCREEN_TESTS += $(BUILD)/test_ui_twofold
SCREEN_TESTS += $(BUILD)/test_ui_boot
SCREEN_TESTS += $(BUILD)/test_ui_perm
SCREEN_TESTS += $(BUILD)/test_ui_weather
SCREEN_TESTS += $(BUILD)/test_ui_chart $(BUILD)/test_ui_tag
SCREEN_TESTS += $(BUILD)/test_ui_board $(BUILD)/test_ui_board_line
SCREEN_TESTS += $(BUILD)/test_ui_answers
SCREEN_TESTS += $(BUILD)/test_ui_chess
SCREEN_TESTS += $(BUILD)/test_ui_names

# The shake's screen (RFC 0019, RFC 0039), once its test is there

SCREEN_TESTS += $(filter $(BUILD)/test_ui_shake,$(TESTS))

run: $(TESTS)
	@rm -rf $(BUILD)/screens
	@failed=0; for t in $(TESTS); do $$t || failed=1; done; exit $$failed

screens: $(SCREEN_TESTS)
	@rm -rf $(BUILD)/screens
	@failed=0; for t in $(SCREEN_TESTS); do $$t || failed=1; done; \
	exit $$failed

# The sources, compiled once into objects for all the tests that compile
# them the same way (#185): the tests' (obj/plain) and the system UI's
# tests', with LVGL's flags and the UI's (obj/ui).  An object's path is
# its source's, under its folder; -MMD -MP name the headers it reads, so
# that an edit compiles it again and links the tests again.  A test with
# flags of its own (TEST_CFLAGS: gettext on) compiles the sources itself,
# with them; a test's own files (TEST_SRCS) are compiled with it.  A
# system UI's test that names the sources its flags matter to (TEST_OWN)
# compiles those alone, and links the objects of the others.  A test's
# flags go in TEST_CFLAGS, never in a CFLAGS of its target: the objects it
# links would take them up.

UI_CFLAGS := -I$(UI) -I$(UIGEN) -DSCREENS_DIR=\"$(BUILD)/screens\"
UI_CFLAGS += -DAPPS_DIR=\"$(BUILD)/apps\"
UI_CFLAGS += -DPICTURES_DIR=\"$(BUILD)/pictures\"
UI_CFLAGS += -DAPPS_DIR=\"$(BUILD)/apps\"
OBJS      := $(patsubst /%.c,$(BUILD)/obj/plain/%.o,$(abspath $(SRCS)))
UI_OBJS   := $(patsubst /%.c,$(BUILD)/obj/ui/%.o, \
               $(abspath $(SRCS) $(UI_SRCS)))

TEST_OWN   = $(SRCS) $(UI_SRCS)
OWN_OBJS   = $(patsubst /%.c,$(BUILD)/obj/ui/%.o,$(abspath $(TEST_OWN)))

$(OBJS): $(BUILD)/obj/plain/%.o: /%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

# The UI's objects are compiled after LVGL's library, and again with each
# new one: another LVGL's headers keep their release's dates, older than
# the objects, so -MMD alone would leave the objects as they are

$(UI_OBJS): $(BUILD)/obj/ui/%.o: /%.c $(LVGL_LIB) | $(BUILD)/inc/lvgl
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) $(LVGL_CFLAGS) $(UI_CFLAGS) -MMD -MP -c -o $@ $<

# Which tests link which (test_uc8253 none)

$(filter $(BUILD)/test_ui_%,$(TESTS)): $(UI_OBJS)
$(filter-out $(BUILD)/test_ui_% $(BUILD)/test_uc8253,$(TESTS)): $(OBJS)
$(filter-out $(BUILD)/test_uc8253,$(TESTS)): $(CLOCK_OBJ)

$(CLOCK_OBJ): fake_clock.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/test_ui_%: test_ui_%.c $(SRCS) $(HDRS) $(UI_SRCS) $(UI_HDRS) \
                    $(LVGL_LIB) | $(BUILD)/inc/lvgl
	$(CC) $(CFLAGS) $(LVGL_CFLAGS) $(TEST_CFLAGS) $(UI_CFLAGS) -o $@ $< \
	  $(TEST_SRCS) $(if $(TEST_CFLAGS),$(TEST_OWN)) \
	  $(if $(TEST_CFLAGS),$(filter-out $(OWN_OBJS),$(UI_OBJS)),$(UI_OBJS)) \
	  $(LVGL_LIB) $(CLOCK_LIBS) $(LDLIBS)

# The system UI in the packs' languages (#88): gettext on, as on the
# device, its slot a folder of the build holding links to the packs that
# the top-level Makefile builds (make packs), read by a gettext of the
# tests' own

PACKS ?= $(ROOT)/build/packs

$(BUILD)/test_ui_langs: fake_gettext.c
$(BUILD)/test_ui_langs: TEST_SRCS := fake_gettext.c
$(BUILD)/test_ui_langs: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-test\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The built-in apps' own manifests, encoded as for the device
# (tools/stage-etc.sh), in APPS_DIR: their permissions' sheets drawn

$(BUILD)/test_ui_langs $(BUILD)/test_ui_radio: $(BUILD)/apps/.stamp
$(BUILD)/test_ui_weather: $(BUILD)/apps/.stamp

PYTHON ?= python3
APP_MANIFESTS := $(wildcard $(APPS_SRC)/*/manifest.toml)

$(BUILD)/apps/.stamp: $(APP_MANIFESTS) $(ROOT)/tools/app-manifest \
                      $(GEN)/.stamp
	@mkdir -p $(@D)
	@for m in $(APP_MANIFESTS); do \
	  PYTHONPATH=$(GEN)/py $(PYTHON) $(ROOT)/tools/app-manifest \
	    $(GEN)/descriptors.pb $$m $(@D) || exit 1; \
	done
	@touch $@

# Settings' Notifications pages in the packs' languages, the same way

$(BUILD)/test_ui_notif_set: fake_gettext.c
$(BUILD)/test_ui_notif_set: TEST_SRCS := fake_gettext.c
$(BUILD)/test_ui_notif_set: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-notif-set\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The apps' names in the packs' languages, the same way, the built-in
# apps' from their own manifests

$(BUILD)/test_ui_names: fake_gettext.c $(BUILD)/apps/.stamp
$(BUILD)/test_ui_names: TEST_SRCS := fake_gettext.c
$(BUILD)/test_ui_names: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-ui-names\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The shake's screen in the packs' languages, the same way

$(BUILD)/test_ui_shake: fake_gettext.c
$(BUILD)/test_ui_shake: TEST_SRCS := fake_gettext.c
$(BUILD)/test_ui_shake: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-ui-shake\" \
  -DPACKS_DIR=\"$(PACKS)\"

# When a thing was (describe.c) in the packs' languages, the same way: two
# files read the translations it is written with

$(BUILD)/test_ui_describe: fake_gettext.c
$(BUILD)/test_ui_describe: TEST_SRCS := fake_gettext.c
$(BUILD)/test_ui_describe: TEST_OWN := $(LIB)/daynames.c $(UI)/text.c
$(BUILD)/test_ui_describe: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-ui-describe\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The Weather app's screens in the packs' languages, the same way: its own
# texts and the system UI's around them, each in its domain

$(BUILD)/test_ui_weather: fake_gettext.c weather_fixture.c weather_fixture.h
$(BUILD)/test_ui_weather: TEST_SRCS := fake_gettext.c weather_fixture.c
$(BUILD)/test_ui_weather: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-ui-weather\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The language's plurals as a program translates them (#88): gettext on,
# the tests' own, its slot a folder of the build

$(BUILD)/test_language: fake_gettext.c
$(BUILD)/test_language: TEST_SRCS := fake_gettext.c
$(BUILD)/test_language: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-language\"

# The days' and months' names (pnut/daynames.h) in the packs' languages:
# gettext on, the tests' own, its slot a folder of the build holding links
# to the packs (make packs)

$(BUILD)/test_daynames: fake_gettext.c
$(BUILD)/test_daynames: TEST_SRCS := fake_gettext.c
$(BUILD)/test_daynames: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-daynames\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The units' names (pnut/units.h), the same way

$(BUILD)/test_units: fake_gettext.c
$(BUILD)/test_units: TEST_SRCS := fake_gettext.c
$(BUILD)/test_units: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-units\" \
  -DPACKS_DIR=\"$(PACKS)\"

# Messages' notifications, the same way: one in Polish, the others English

$(BUILD)/test_messages: fake_gettext.c
$(BUILD)/test_messages: TEST_SRCS := fake_gettext.c
$(BUILD)/test_messages: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-messages\" \
  -DPACKS_DIR=\"$(PACKS)\"

# The Board's pictures: made-up apps' sets, drawn in text in pictures/,
# their files made as a built-in app's are (tools/mkpictures.py)

PYTHON   ?= python3
PICTURES := $(patsubst pictures/%.txt,$(BUILD)/pictures/%.pic, \
              $(wildcard pictures/*.txt))

$(PICTURES): $(BUILD)/pictures/%.pic: pictures/%.txt \
                                      $(ROOT)/tools/mkpictures.py
	@mkdir -p $(dir $@)
	@$(PYTHON) $(ROOT)/tools/mkpictures.py $< $@ > /dev/null

$(BUILD)/test_ui_board $(BUILD)/test_ui_board_line: $(PICTURES)
$(BUILD)/test_ui_pictures: $(PICTURES)

# The Chess app's pieces, made as the device's build makes them
# (tools/stage-usr.sh), beside the manifests: a rule of their own, so that
# manifests already there do not pass for them

CHESS := $(BUILD)/apps/org.pnut.chess/chess.pic

$(CHESS): $(APPS_SRC)/chess/manifest.toml $(APPS_SRC)/chess/chess.txt \
          $(ROOT)/tools/mkpictures.py
	@mkdir -p $(dir $@)
	@$(PYTHON) $(ROOT)/tools/mkpictures.py --manifest $< $(BUILD)/apps

$(BUILD)/test_ui_chess: $(BUILD)/apps/.stamp $(CHESS)
$(BUILD)/test_ui_langs: $(CHESS)

# Memory that runs out, and what is freed: the linker's --wrap of malloc()
# and free(), for the link alone, so that these tests share the objects

$(BUILD)/test_ui_board: LDLIBS += -Wl,--wrap=malloc
$(BUILD)/test_ui_answers $(BUILD)/test_ui_pictures: \
  LDLIBS += -Wl,--wrap=malloc,--wrap=free

# The T-Deck Max's e-paper driver, the nuttx fork's own: its file, with
# the kernel's parts it needs faked (fake_nuttx) and NuttX's own headers
# for the rest, after the computer's.  Only where the nuttx submodule is
# checked out (UC8253, above), which the unit job on GitHub does not do.

ifneq ($(UC8253),)
$(BUILD)/test_uc8253: test_uc8253.c $(UC8253) $(wildcard fake_nuttx/nuttx/*.h)
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O1 -g -Wall -Werror -I$(CURDIR)/fake_nuttx \
	  -I$(dir $(UC8253)) -idirafter $(ROOT)/nuttx/include $(CMOCKA_CFLAGS) \
	  -o $@ $< $(CMOCKA_LIBS)
endif

# The HTTP client's and the Radio directory's: a server of the tests'
# own, on 127.0.0.1.  The HTTP client's connect() is the test's (its
# __wrap_connect()), which takes a public address to that server; so are
# getaddrinfo() and freeaddrinfo(), for a name with several addresses.

$(BUILD)/test_http $(BUILD)/test_netradio_dir: fake_server.c fake_server.h
$(BUILD)/test_http $(BUILD)/test_netradio_dir: TEST_SRCS := fake_server.c
$(BUILD)/test_http: TEST_CFLAGS := \
  -Wl,--wrap=connect,--wrap=getaddrinfo,--wrap=freeaddrinfo

# The fetch helper's: the same server, on a loop with a worker; its
# connect() and getaddrinfo() the test's, for made-up names and a lookup
# held as a cancel does not end one; its fsync() too, for a flush that
# ends past the deadline, and its recv(), for a fetch stopped with bytes
# received and not yet handed over

$(BUILD)/test_fetch: fake_server.c fake_server.h
$(BUILD)/test_fetch: TEST_SRCS := fake_server.c
$(BUILD)/test_fetch: TEST_CFLAGS := \
  -Wl,--wrap=connect,--wrap=getaddrinfo,--wrap=freeaddrinfo \
  -Wl,--wrap=fsync,--wrap=recv

# It times how long the loop's thread is held (a cancel, the loop
# destroyed with a fetch under way): on the computer's clock as it is, not
# the tests' own, which leaves out such a wait as a runner's pause

$(BUILD)/test_fetch: CLOCK_LIBS :=

# Safe file writes': their fsync() the test's, to fail as a disk does

$(BUILD)/test_file: TEST_CFLAGS := -Wl,--wrap=fsync

# The Radio app's: its directory a server of the tests' own too; its
# fake system UI takes a List as the system UI does (applist.c); its
# getaddrinfo() the test's, a lookup held as a cancel does not end one

$(BUILD)/test_netradio_app: fake_server.c fake_server.h $(UI)/applist.c \
                            $(UI)/applist.h
$(BUILD)/test_netradio_app: TEST_SRCS := fake_server.c $(UI)/applist.c
$(BUILD)/test_netradio_app: TEST_CFLAGS := -I$(UI) -Wl,--wrap=getaddrinfo

# Background jobs': the computer gives a test's threads no priorities, so
# the test keeps them itself

$(BUILD)/test_background: TEST_CFLAGS := \
  -Wl,--wrap=pthread_setschedprio,--wrap=pthread_getschedparam

# The clients' and the services' with a send buffer of one message, the
# least there is (PNUT_LIB_SENDBUF), as qemu has it: test_ipc.c again, the
# library compiled with it

$(BUILD)/test_ipc_small: TEST_CFLAGS := -DCONFIG_PNUT_LIB_SENDBUF=4096
$(BUILD)/test_ipc_small: test_ipc.c $(SRCS) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(TEST_CFLAGS) -o $@ $< $(SRCS) $(CLOCK_LIBS) $(LDLIBS)

# Audio's stream: the same server, serving MP3, which the stream's HTTP
# client, public addresses only, is let reach (the tests' own
# pnut_http_init(), the linker's --wrap); the stream's test counts the
# decoder's top-ups on their way (the same)

$(BUILD)/test_stream $(BUILD)/test_audio: fake_server.c fake_server.h
$(BUILD)/test_stream $(BUILD)/test_audio: TEST_SRCS := fake_server.c
$(BUILD)/test_stream: TEST_CFLAGS := \
  -Wl,--wrap=pnut_mp3_push,--wrap=pnut_http_init
$(BUILD)/test_audio: TEST_CFLAGS := -Wl,--wrap=pnut_http_init

# No memory for Chess's engine: the linker's --wrap of the call that makes it

$(BUILD)/test_chessapp: LDLIBS += -Wl,--wrap=chess_engine_new

# Chess's rules: a second move generator, the tests' own and made
# another way, to count moves against

$(BUILD)/test_chess: chess_ref.c chess_ref.h
$(BUILD)/test_chess: TEST_SRCS := chess_ref.c

# Telephony's word to Messages, whose answer a test loses on its way

$(BUILD)/test_telephony: LDLIBS += -Wl,--wrap=pnut_messages_set_state

# Messages' transports: the store's writes are held, or fail, and what is
# pushed finds no room, as the test asks, for what comes meanwhile

$(BUILD)/test_transports: TEST_CFLAGS := \
  -Wl,--wrap=store_write_run,--wrap=pnut_stream_push

# Weather's: a made-up forecast they share

WEATHER_TESTS := $(BUILD)/test_weather_source $(BUILD)/test_weather_store
WEATHER_TESTS += $(BUILD)/test_weather_rules

$(WEATHER_TESTS): weather_fixture.c weather_fixture.h
$(WEATHER_TESTS): TEST_SRCS := weather_fixture.c

# ... and its texts, in the packs' languages, gettext on

$(BUILD)/test_weather_words: weather_fixture.c weather_fixture.h
$(BUILD)/test_weather_words: fake_gettext.c
$(BUILD)/test_weather_words: TEST_SRCS := weather_fixture.c fake_gettext.c
$(BUILD)/test_weather_words: TEST_CFLAGS := -DCONFIG_LIBC_LOCALE_GETTEXT \
  -DCONFIG_LIBC_LOCALE_PATH=\"$(BUILD)/locale-weather\" \
  -DPACKS_DIR=\"$(PACKS)\"

# ... and its fetches', as the fetch helper's; its file's job refused too

$(BUILD)/test_weather_fetch: weather_fixture.c weather_fixture.h
$(BUILD)/test_weather_fetch: fake_server.c fake_server.h
$(BUILD)/test_weather_fetch: TEST_SRCS := weather_fixture.c fake_server.c
$(BUILD)/test_weather_fetch: TEST_CFLAGS := \
  -Wl,--wrap=connect,--wrap=getaddrinfo,--wrap=freeaddrinfo,--wrap=fsync \
  -Wl,--wrap=pnut_job_submit_drop

# ... and the app's: the same server in the service's place; its fake system
# UI takes a List as the system UI does (applist.c)

$(BUILD)/test_weather_app: weather_fixture.c weather_fixture.h
$(BUILD)/test_weather_app: fake_server.c fake_server.h
$(BUILD)/test_weather_app: $(UI)/applist.c $(UI)/applist.h
$(BUILD)/test_weather_app: TEST_SRCS := weather_fixture.c fake_server.c \
  $(UI)/applist.c
$(BUILD)/test_weather_app: TEST_CFLAGS := -I$(UI) \
  -Wl,--wrap=connect,--wrap=getaddrinfo,--wrap=freeaddrinfo \
  -Wl,--wrap=pnut_job_submit_drop,--wrap=pnut_ui_ask

# The cryptography's published vectors

$(BUILD)/test_crypto: crypto_vectors.h

# The shell's commands, test_<command>_cmd: each test compiles its command
# (src/commands/<command>.c), which includes NuttX's configuration

CMD_TESTS := $(filter $(BUILD)/test_%_cmd,$(TESTS))

$(CMD_TESTS): $(BUILD)/test_%_cmd: $(ROOT)/src/commands/%.c
$(CMD_TESTS): TEST_CFLAGS := -I$(CURDIR)/fake_nuttx

# Sealed key files: the system's calls that write a file fail for a test at
# the step it asks for, as does the source of random bytes, and memory
# given back is searched for keys (the test's own __wrap_ calls)

$(BUILD)/test_keyfile: TEST_CFLAGS := \
  -Wl,--wrap=open,--wrap=write,--wrap=fsync,--wrap=rename,--wrap=free

# The mesh layer's files, whose fsync() a test makes fail as a disk does;
# and its texts to and from the real Messages, whose store's writes are
# held, or fail, and whose pushes find no room, as test_transports has them

$(BUILD)/test_mesh_files: LDLIBS += -Wl,--wrap=fsync
$(BUILD)/test_mesh_files: LDLIBS += -Wl,--wrap=rename,--wrap=read
$(BUILD)/test_mesh_carry: LDLIBS += \
  -Wl,--wrap=store_write_run,--wrap=pnut_stream_push

# ... and its providers' orders, whose pushes find no room, as the test asks

$(BUILD)/test_mesh_link: LDLIBS += -Wl,--wrap=pnut_stream_push

# ... and the layer whole and its parts whose loop is let run turn by turn

$(BUILD)/test_mesh $(BUILD)/test_mesh_nets $(BUILD)/test_mesh_radio: \
  mesh_turns.h

# ... and its calls, whose answers are counted on their way; the developer's
# command is among those who make them: the test compiles it, which includes
# NuttX's configuration (in LDLIBS, so that the test shares the objects)

$(BUILD)/test_mesh_calls: mesh_turns.h $(ROOT)/src/commands/mesh.c \
                          $(ROOT)/src/commands/outside.h
$(BUILD)/test_mesh_calls: LDLIBS += -I$(CURDIR)/fake_nuttx \
  -Wl,--wrap=pnut_reply

# The MeshCore provider's, which read MeshCore's test vectors (mc_vectors.c)

MC_TESTS := $(BUILD)/test_mc_vectors $(BUILD)/test_mc_packet
MC_TESTS += $(BUILD)/test_mc_text $(BUILD)/test_mc_advert
MC_TESTS += $(BUILD)/test_mc_crypt $(BUILD)/test_mc_channel
MC_TESTS += $(BUILD)/test_mc_fuzz $(BUILD)/test_meshcore
MC_BENCH_TESTS := $(BUILD)/test_mc_traffic $(BUILD)/test_mc_hear
MC_BENCH_TESTS += $(BUILD)/test_mc_say $(BUILD)/test_mc_announce
MC_TESTS += $(MC_BENCH_TESTS)

$(MC_TESTS): mc_vectors.c mc_vectors.h
$(MC_TESTS): TEST_SRCS := mc_vectors.c

# ... what it hears and sends, on a bench with the simulated radio; and
# packets broken on purpose, for one of those and the test after them

$(MC_BENCH_TESTS): mc_bench.c mc_bench.h
$(MC_BENCH_TESTS): TEST_SRCS := mc_vectors.c mc_bench.c
$(BUILD)/test_mc_traffic: mc_broken.c mc_broken.h
$(BUILD)/test_mc_traffic: TEST_SRCS += mc_broken.c
$(BUILD)/test_mc_fuzz: mc_broken.c mc_broken.h
$(BUILD)/test_mc_fuzz: TEST_SRCS := mc_vectors.c mc_broken.c

# ... and its broken packets, with the compiler's checks of memory and of
# undefined behaviour on in every source.  With them GCC warns of what it
# does not without, in a source that no packet reaches: that warning is no
# error here.

$(BUILD)/test_mc_fuzz: TEST_CFLAGS := \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -Wno-error=stringop-overflow

# ... and its cryptography and channels, with the same checks, but only the
# few sources these two need: all of them would take a minute and a half for
# each.  What those sources have that no test calls is left out of the link.

$(BUILD)/test_mc_crypt $(BUILD)/test_mc_channel: TEST_CFLAGS := \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  -ffunction-sections -Wl,--gc-sections
$(BUILD)/test_mc_crypt $(BUILD)/test_mc_channel: SRCS := \
  $(MESHCORE)/mc_crypt.c $(MESHCORE)/mc_channel.c $(MESHCORE)/mc_presets.c \
  $(LIB)/crypto.c $(LIB)/name.c $(RADIOS)/rules.c \
  $(GEN)/pnut/meshcore.settings.c

$(BUILD)/%: %.c $(SRCS) $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(TEST_CFLAGS) -o $@ $< $(TEST_SRCS) \
	  $(if $(TEST_CFLAGS),$(SRCS),$(OBJS)) $(CLOCK_LIBS) $(LDLIBS)

# Named for LVGL's version, so that another version is built afresh.  The
# link makes it <lvgl/lvgl.h>, as nuttx-apps gives it on the device.

$(LVGL_LIB): $(LVGL_OBJS)
	@rm -f $@
	@$(AR) rcs $@ $^
	@mkdir -p $(BUILD)/inc
	@ln -sfn $(LVGL) $(BUILD)/inc/lvgl

$(BUILD)/inc/lvgl:
	@mkdir -p $(BUILD)/inc
	@ln -sfn $(LVGL) $@

$(BUILD)/$(LVGL_NAME)/%.o: $(LVGL)/%.c lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) $(LVGL_CFLAGS) -c -o $@ $<

# The headers each object reads (-MMD -MP): after run, which stays the
# first rule, the one `make test` makes

-include $(wildcard $(OBJS:.o=.d) $(UI_OBJS:.o=.d) $(CLOCK_OBJ:.o=.d))
