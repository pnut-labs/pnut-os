############################################################################
# pnut-os/src/apps/chess/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# Chess's library, built into nuttx-apps' library: the rules, their
# notation, a game kept and saved, the engine

CSRCS     = chess.c chessfen.c chesssan.c chessgame.c
CSRCS    += chesseval.c chessengine.c

# The Chess app (RFC 0037): pnut_chess, the service org.pnut.chess, on the
# library above

ifneq ($(CONFIG_PNUT_APP_CHESS_UI),)
PROGNAME  = pnut_chess
PRIORITY  = SCHED_PRIORITY_DEFAULT
STACKSIZE = $(CONFIG_PNUT_APP_CHESS_STACKSIZE)
MODULE    = $(CONFIG_PNUT_APP_CHESS_UI)

MAINSRC   = main.c
CSRCS    += chessapp.c chesswords.c chessstore.c

GENDIR    = $(realpath $(APPDIR)/external)/../build/gen
CFLAGS   += ${INCDIR_PREFIX}$(GENDIR)
CFLAGS   += ${INCDIR_PREFIX}$(APPDIR)/netutils/nanopb/nanopb
endif

include $(APPDIR)/Application.mk
