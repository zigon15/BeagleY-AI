"""Run the R5F sleep code against the SDK scheduler after building r5-freertos-dsp."""

import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
WKUP = ROOT / "build/r5-freertos-dsp/work/obj/wkup"


@unittest.skipUnless((WKUP / "freertos/ClockP_freertos.c").is_file(), "build r5-freertos-dsp first")
class TicklessTests(unittest.TestCase):
    def test_scheduler_and_wakeup(self):
        self.run_timer(WKUP)

    def test_dsp_timer_and_ipc_wakeup(self):
        self.run_timer(WKUP.parent / "dsp", "-DTEST_C75")

    def run_timer(self, core, *flags):
        sdk = next((ROOT / "sdk").glob("ti-processor-sdk-rtos-*/mcu_plus_sdk*/source"))
        port = sdk / "kernel/freertos"
        kernel = port / "FreeRTOS-Kernel"
        with tempfile.TemporaryDirectory(dir=core) as tmp:
            test = Path(tmp) / "tickless"
            subprocess.run([
                "cc", "-std=c11", "-O2", "-Wall", "-Werror", *flags,
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                "-DSOC_J722S", "-DBUILD_WKUP_R5", "-DportPOINTER_SIZE_TYPE=uintptr_t",
                "-I", ROOT / "projects/r5-freertos-dsp/src/mcu",
                "-I", ROOT / "projects/r5-freertos-dsp/src/shared", "-I", sdk,
                "-I", kernel, "-I", kernel / "include", "-I", port / "portable/TI_ARM_CLANG/ARM_CR5F",
                Path(__file__).with_name("r5_tickless.c"), kernel / "list.c",
                core / "freertos/ClockP_freertos.c", "-o", test,
            ], check=True)
            subprocess.run([test], check=True, timeout=5)
