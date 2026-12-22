"""Exercise the R5 console and boot report with the project's SDK configuration."""

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from projects.netboot import image


PROJECT = Path(__file__).resolve().parents[1]
ROOT = PROJECT.parents[1]
WKUP = ROOT / "build/r5-freertos-dsp/work/obj/wkup"
SRC = PROJECT / "src"


@unittest.skipUnless((WKUP / "generated/ti_drivers_open_close.h").is_file(), "build r5-freertos-dsp first")
class BootTests(unittest.TestCase):
    def test_sram_prefetch_and_fallback(self):
        with tempfile.TemporaryDirectory(dir=WKUP) as tmp:
            reader = Path(tmp) / "reader"
            subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Werror", "-I", SRC / "sbl",
                            Path(__file__).with_name("r5_fat.c"), "-o", reader], check=True)
            sd = WKUP.parents[2] / "sd"
            standalone = sd / "sd.img"
            app = (sd / "stage/boot/app").read_bytes()
            self.assertEqual(subprocess.check_output([reader, standalone]), app)

            # The paired card uses FAT32 at a different LBA, without tiboot3.bin.
            boot = Path(tmp) / "boot.img"
            image._make_fat(boot, {"app": app})
            volume = boot.read_bytes()
            start, count = struct.unpack_from("<II", volume, 28)
            disk = Path(tmp) / "card"
            mbr = bytearray(512)
            mbr[510:] = b"\x55\xaa"
            struct.pack_into("<B3xII", mbr, 450, 12, start, count)
            with disk.open("wb") as f:
                f.write(mbr)
                f.seek(start * 512)
                f.write(volume)
            self.assertEqual(subprocess.check_output([reader, disk]), app)

            # A bad link on the second FAT sector, an oversized app, or
            # a partition ending inside the app must all force normal open.
            reserved, = struct.unpack_from("<H", volume, 14)
            for offset, value in [
                ((start + reserved + 1) * 512, 177),
                (start * 512 + volume.index(b"APP        ") + 28, 256 * 1024 + 1),
                (458, 2048),
            ]:
                with self.subTest(offset=offset), disk.open("r+b") as f:
                    f.seek(offset)
                    old = f.read(4)
                    f.seek(offset)
                    f.write(struct.pack("<I", value))
                    f.flush()
                    self.assertEqual(subprocess.run([reader, disk], stdout=subprocess.DEVNULL).returncode, 1)
                    f.seek(offset)
                    f.write(old)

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
                "-DENABLE_SCICLIENT_DIRECT", "-I", SRC / "app", "-I", SRC / "shared", "-I", WKUP / "generated", "-I", sdk,
                "-I", sdk / "kernel/freertos/FreeRTOS-Kernel/include",
                "-I", sdk / "kernel/freertos/portable/TI_ARM_CLANG/ARM_CR5F",
                Path(__file__).with_name("r5_boot.c"), sdk / "kernel/nortos/dpl/common/printf.c",
                "-o", test,
            ], check=True)
            subprocess.run([test], check=True, timeout=5)
