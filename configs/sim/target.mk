############################################################################
# pnut-os/configs/sim/target.mk
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

# NuttX's simulator, run as a program on the computer.

BOARD_CONFIG = sim:nsh
RUN          = $(NUTTX)/nuttx

# libpnut's unit tests, built as programs (src/tests), run in the simulator;
# then two copies of it, whose radios hear each other; and two that talk over
# MeshCore, whole: about two minutes, most of it packets on the air

TEST         = $(PYTHON) $(ROOT)/tools/sim-test.py $(NUTTX)/nuttx \
               pnut_test_conn pnut_test_gen pnut_test_ipc pnut_test_json \
               pnut_test_loop pnut_test_msg pnut_test_node pnut_test_pool \
               pnut_test_ready pnut_test_timer pnut_test_topic \
               pnut_test_tz pnut_test_worker pnut_test_background \
               pnut_test_crypto pnut_test_keyfile \
               pnut_test_board pnut_test_power pnut_test_settings \
               pnut_test_settings_cache pnut_test_states \
               pnut_test_wallclock && \
               $(PYTHON) $(ROOT)/tools/sim-lora-test.py $(NUTTX)/nuttx && \
               $(PYTHON) $(ROOT)/tools/sim-mesh-test.py $(NUTTX)/nuttx
