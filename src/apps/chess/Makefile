############################################################################
# pnut-os/src/apps/chess/Makefile
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

include $(APPDIR)/Make.defs

# Chess's library, built into nuttx-apps' library: the rules, their
# notation, a game kept and saved, the engine (the app comes with its
# screens)

CSRCS     = chess.c chessfen.c chesssan.c chessgame.c
CSRCS    += chesseval.c chessengine.c

include $(APPDIR)/Application.mk
