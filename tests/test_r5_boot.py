"""Exercise the R5 console and boot report with the project's SDK configuration."""

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
WKUP = ROOT / "build/r5-freertos-dsp/work/obj/wkup"
SRC = ROOT / "projects/r5-freertos-dsp/src"


@unittest.skipUnless((WKUP / "generated/ti_drivers_open_close.h").is_file(), "build r5-freertos-dsp first")
class BootTests(unittest.TestCase):
    def test_multicore_image_contains_only_wkup_and_c75(self):
        obj = WKUP.parent
        image = (obj / "app.multicore").read_bytes()
        magic, count, device = struct.unpack_from("<4sII", image)
        self.assertEqual((magic, count, device), (b"MSTR", 2, 55))
        for index, (core_id, name) in enumerate(((1, "wkup"), (3, "dsp"))):
            core, offset = struct.unpack_from("<II", image, 16 + 8 * index)
            self.assertEqual(core, core_id)
            expected = (obj / name / f"{name}.rprc").read_bytes()
            self.assertTrue(image.startswith(expected, offset), name)

    def test_async_console_and_boot_profile(self):
        sdk = next((ROOT / "sdk").glob("ti-processor-sdk-rtos-*/mcu_plus_sdk*/source"))
        with tempfile.TemporaryDirectory(dir=WKUP) as tmp:
            test = Path(tmp) / "boot"
            subprocess.run([
                "cc", "-std=c11", "-O2", "-Wall", "-Werror", "-DSOC_J722S", "-DBUILD_WKUP_R5",
                "-DENABLE_SCICLIENT_DIRECT", "-I", SRC / "mcu", "-I", SRC / "shared", "-I", WKUP / "generated", "-I", sdk,
                "-I", sdk / "kernel/freertos/FreeRTOS-Kernel/include",
                "-I", sdk / "kernel/freertos/portable/TI_ARM_CLANG/ARM_CR5F",
                Path(__file__).with_name("r5_boot.c"), sdk / "kernel/nortos/dpl/common/printf.c",
                "-o", test,
            ], check=True)
            subprocess.run([test], check=True, timeout=5)
