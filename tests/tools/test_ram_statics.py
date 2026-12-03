############################################################################
# pnut-os/tests/tools/test_ram_statics.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/ram_statics.py: the device build's map read for pnut-os's
objects' .bss and .data in the ESP32-S3's internal RAM (#180), which a
flat build keeps all the time, out of the kernel's heap."""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "tools", "ram_statics.py")

# Objects of a tree at /work/pnut-os, named as nuttx-apps names them: the
# source, then the directory it was compiled in, '/' made '.'

LIB = "/work/pnut-os/nuttx/staging/libapps.a"
RADIOS = LIB + "(main.c.work.pnut-os.src.radios_1.o)"
SENSORS = LIB + "(main.c.work.pnut-os.src.sensors_1.o)"
MESSAGES = LIB + "(msgapp.c.work.pnut-os.src.apps.messages_1.o)"
GEN = LIB + "(board.pnut.c.work.pnut-os.src.lib_1.o)"
SCHED = "/work/pnut-os/nuttx/staging/libsched.a(nx_start.o)"
NSH = LIB + "(nsh_init.c.work.pnut-os.apps.system.nsh_1.o)"
OTHER = ("/work/pnut-os-other/nuttx/staging/libapps.a"
         "(main.c.work.pnut-os-other.src.radios_1.o)")

MEMORY = """\
Memory Configuration

Name             Origin             Length             Attributes
iram0_0_seg      0x40374000         0x00046000         xr
dram0_0_seg      0x3fc88000         0x00042000         rw
drom0_0_seg      0x3c000080         0x00ffff80         r
extern_ram_seg   0x3c000080         0x01ffff80         xrw
*default*        0x00000000         0xffffffff

"""

DISCARDED = f"""\
Discarded input sections

 .bss           0x00000000     0x4000 {RADIOS}
 .bss.huge      0x00000000     0x4000 {SENSORS}

"""


def map_text(bss, data="", memory=MEMORY):
    """A map: the memory, the discarded sections, then the layout"""
    return (memory + DISCARDED +
            "Linker script and memory map\n\n"
            ".dram0.bss      0x3fc99800    0x1e500\n"
            "                0x3fc99800                        "
            "_bss_start = ABSOLUTE (.)\n"
            " *(.bss .bss.*)\n" + bss +
            ".dram0.data     0x3fcb8900     0x674c load address "
            "0x00015780\n"
            " *(.data .data.*)\n" + data +
            ".flash.rodata   0x3c180000    0x6d864 load address "
            "0x00180000\n"
            f" .rodata.g_table\n"
            f"                0x3c180000     0x8000 {SENSORS}\n")


# The tree's objects: the radios' state in one static (its name wrapped
# onto two lines), the sensors' in two that add up, the Messages app's
# under the limit, a generated file's .data; a big .bss of NuttX's and of
# another tree's, the same static at 0 (dropped), one in external RAM

BSS = f"""\
 .bss.g_idletcb
                0x3fc99800       0xd8 {SCHED}
                0x3fc99800                g_idletcb
 .bss.radio$0   0x3fcab668     0x2f48 {RADIOS}
 .bss.loc$1     0x3fcae5b0     0x19f0 {SENSORS}
 .bss.mo$0      0x3fcaffa0      0x438 {SENSORS}
 .bss.a_rather_long_name_that_wraps
                0x3fcb03d8      0x200 {MESSAGES}
 .bss.small     0x3fcb05d8        0x4 {MESSAGES}
 .bss           0x3fcb05dc        0x0 {RADIOS}
 .bss.g_iob_pool
                0x3fcb05e0     0xa3c9 {SCHED}
 .bss.g_buffer  0x3fcba9b0     0x8000 {NSH}
 .bss.radio$0   0x3fcc29b0     0x2f48 {OTHER}
 *fill*         0x3fcc58f8        0x8
 COMMON         0x3fcc5900       0x10 {GEN}
                0x3fcc5900                g_common
 .bss.far       0x3c100000     0x4000 {RADIOS}
"""

DATA = f"""\
 .data          0x3fcb9100        0x0 {RADIOS}
 .data.g_motor  0x3fcb9100        0x8 {GEN}
"""

# The same tree once its state is on the heap

BSS_FIXED = f"""\
 .bss.g_idletcb
                0x3fc99800       0xd8 {SCHED}
 .bss.a_rather_long_name_that_wraps
                0x3fcb03d8      0x200 {MESSAGES}
 .bss.small     0x3fcb05d8        0x4 {MESSAGES}
 .bss.g_iob_pool
                0x3fcb05e0     0xa3c9 {SCHED}
 .bss.radio$0   0x3fcc29b0     0x2f48 {OTHER}
"""


class TestRamStatics(unittest.TestCase):
    def run_tool(self, text, *args, root="/work/pnut-os"):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "nuttx.map")
            with open(path, "w") as f:
                f.write(text)
            return subprocess.run([sys.executable, TOOL, path, root,
                                   *args],
                                  capture_output=True, text=True)

    def test_fails_naming_the_objects_over(self):
        r = self.run_tool(map_text(BSS, DATA))
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        out = r.stdout
        self.assertIn("src/radios/main.c", out)
        self.assertIn("12104", out)
        self.assertIn(".bss.radio$0", out)

        # The sensors': two statics, summed, each named

        self.assertIn("src/sensors/main.c", out)
        self.assertIn("7720", out)
        self.assertIn(".bss.loc$1", out)
        self.assertIn(".bss.mo$0", out)

        # Under the limit, not listed: the Messages app (516), a generated
        # file (24); NuttX's and nuttx-apps' are not pnut-os's, another
        # tree's not this one's; external RAM, discarded, flash: not
        # internal RAM

        self.assertNotIn("src/apps/messages", out)
        self.assertNotIn("board.pnut.c", out)
        self.assertNotIn("nx_start", out)
        self.assertNotIn("nsh_init", out)
        self.assertNotIn("pnut-os-other", out)
        self.assertNotIn(".bss.far", out)
        self.assertNotIn(".bss.huge", out)
        self.assertNotIn("g_table", out)

        # The biggest first

        self.assertLess(out.index("src/radios/main.c"),
                        out.index("src/sensors/main.c"))

    def test_passes_when_none_over(self):
        r = self.run_tool(map_text(BSS_FIXED))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("src/apps/messages/msgapp.c", r.stdout)
        self.assertIn("516", r.stdout)

    def test_limit_given(self):
        r = self.run_tool(map_text(BSS_FIXED), "512")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("src/apps/messages/msgapp.c", r.stdout)
        self.assertIn(".bss.a_rather_long_name_that_wraps", r.stdout)

    def test_root_with_trailing_slash(self):
        r = self.run_tool(map_text(BSS, DATA), root="/work/pnut-os/")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("src/radios/main.c", r.stdout)

    def test_no_objects_of_the_tree(self):
        # A map of another tree passes nothing: it is an error

        r = self.run_tool(map_text(BSS, DATA), root="/elsewhere/pnut-os")
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn("no pnut-os objects", r.stderr)

    def test_no_internal_ram(self):
        # The simulator's or another chip's map: no dram0_0_seg

        memory = MEMORY.replace("dram0_0_seg", "dram_other ")
        r = self.run_tool(map_text(BSS, DATA, memory=memory))
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn("dram0_0_seg", r.stderr)

    def test_no_map(self):
        r = subprocess.run([sys.executable, TOOL, "/nonexistent/nuttx.map",
                            "/work/pnut-os"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn("nuttx.map", r.stderr)

    def test_not_a_map(self):
        r = self.run_tool("hello\n")
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
