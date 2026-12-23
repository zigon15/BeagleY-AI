"""Exercise SD conversion with ordinary, unmounted MBR images under arbitrary project names."""

import hashlib
import io
import queue
import shutil
import struct
import subprocess
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import netboot
import flash
from projects.netboot import deploy, image

TOOLS = deploy.HERE.parents[1] / "sdk/mtools/usr/bin"
LOADER = b"\x30\x82" + bytes(701)
APP = b"payload" + bytes(8192)


def fat(command, volume, *args, data=None):
    return subprocess.check_output([shutil.which(command) or TOOLS / command, "-i", volume, *args], input=data)


@unittest.skipUnless(shutil.which("mformat") or (TOOLS / "mformat").is_file(), "install mtools first")
class ImageTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.project = self.root / "projects/sample"
        self.project.mkdir(parents=True)
        self.build = self.root / "build/sample"
        self.sd = self.build / "sd/sd.img"
        self.sd.parent.mkdir(parents=True)
        self.info = self.sd.with_name("build-info.txt")
        self.cache = self.build / "deploy"
        self.enterContext(redirect_stdout(io.StringIO()))

    def make_sd(self, linux=False):
        # The source geometry deliberately differs from both the projects and the card.
        start, blocks = 4096, 131072 if linux else 65536
        root = start + blocks
        mbr = bytearray(512)
        mbr[510:] = b"\x55\xaa"
        struct.pack_into("<B3xB3xII", mbr, 446, 128, 12 if linux else 14, start, blocks)
        if linux:
            struct.pack_into("<B3xB3xII", mbr, 462, 0, 0x83, root, 32768)
        with self.sd.open("wb") as disk:
            disk.write(mbr)
            disk.truncate((root + (32768 if linux else 0)) * 512)
        self.fat = f"{self.sd}@@{start * 512}"
        fat("mformat", self.fat, *(["-F"] if linux else []), "-H", str(start), "-T", str(blocks), "::")
        fat("mcopy", self.fat, "-", "::tiboot3.bin", data=LOADER)
        if linux:
            self.root_offset = root * 512
            subprocess.run(["mkfs.ext4", "-q", "-F", "-b", "4096", "-E",
                            f"offset={self.root_offset}", self.sd, "4096"], check=True)
            fat("mmd", self.fat, "::extlinux")
            config = (b"label example\n  linux /Image\n  fdt /board.dtb\n"
                      b"  append earlycon=ns16550a,mmio32,0x02800000 console=ttyS2,1000000n8 "
                      b"root=PARTUUID=01234567-02 rootwait rw\n")
            for name, data in [("tispl.bin", b"spl"), ("u-boot.img", b"uboot"), ("Image", b"kernel"),
                               ("board.dtb", b"tree"), ("extlinux/extlinux.conf", config)]:
                fat("mcopy", self.fat, "-", "::" + name, data=data)
        else:
            fat("mcopy", self.fat, "-", "::app", data=APP)
            fat("mmd", self.fat, "::assets")
            fat("mcopy", self.fat, "-", "::assets/Extra File.txt", data=b"extra")
        self.sign()

    def sign(self):
        with self.sd.open("rb") as stream:
            checksum = hashlib.file_digest(stream, "sha256").hexdigest()
        self.info.write_text(f"{checksum}  sd.img\n")

    def add_data(self, payload):
        with self.sd.open("r+b") as disk:
            start = disk.seek(0, 2)//512
            disk.write(payload)
            disk.seek(462)
            disk.write(struct.pack("<B3xB3xII", 0, 0xda, start, len(payload)//512))
        self.sign()
        self.info.write_text(self.info.read_text()+deploy.DATA_TAG+"\n")
        return start

    def test_project_data_conversion_and_standalone_expansion(self):
        self.make_sd()
        data = b"MODEL012"*1024
        start = self.add_data(data)
        desc, parts = self.prepare()
        self.assertTrue(deploy.uses_data(parts))
        self.assertEqual(parts[1:3], (b"", b""))
        self.assertEqual(parts[-1], data)
        self.assertEqual((self.cache / "data.img").read_bytes(), data)
        self.assertFalse((self.cache / "rootfs.ext4").exists())
        self.assertEqual(fat("mcopy", self.cache / "boot.img", "::app", "-"), APP)
        self.assertEqual(self.prepare(), (desc, parts))
        (self.cache / "data.img").write_bytes(b"damaged")
        self.assertEqual(self.prepare()[1][-1], data)
        with self.sd.open("rb") as source, tempfile.TemporaryFile() as card:
            flash.write_project_data(source, card, 32 << 30)
            self.assertEqual(card.tell(), 512)
            card.seek(470)
            self.assertEqual(struct.unpack("<II", card.read(8)), (start, (32 << 21)-start))
            card.seek(start*512)
            self.assertEqual(card.read(), data)
        with self.assertRaisesRegex(ValueError, "exclusive"):
            deploy.manifest("rtos", {"tiboot3.bin": LOADER, "boot.img": APP,
                                     "rootfs.ext4": data, "data.img": data})

    def test_project_data_requires_explicit_marker_and_valid_geometry(self):
        self.make_sd()
        self.info.write_text(self.info.read_text()+deploy.DATA_TAG+"\n")
        with self.assertRaisesRegex(ValueError, "Missing RTOS"):
            self.prepare()
        self.add_data(bytes(4096))
        self.sign()
        with self.assertRaises(ValueError):
            self.prepare()
        for offset, value in [(466, b"\x83"), (470, struct.pack("<I", 4096)),
                              (474, struct.pack("<I", 100000))]:
            with self.sd.open("r+b") as disk:
                disk.seek(offset)
                before = disk.read(len(value))
                disk.seek(offset)
                disk.write(value)
            self.sign()
            self.info.write_text(self.info.read_text()+deploy.DATA_TAG+"\n")
            with self.assertRaisesRegex(ValueError, "Invalid RTOS"):
                self.prepare()
            with self.sd.open("rb") as source, tempfile.TemporaryFile() as card:
                with self.assertRaises(RuntimeError):
                    flash.write_project_data(source, card, 32 << 30)
                self.assertEqual(card.seek(0, 2), 0)
            with self.sd.open("r+b") as disk:
                disk.seek(offset)
                disk.write(before)

    def prepare(self):
        project, source = deploy.bundles(self.root)["sample"]
        self.assertEqual((project, source), (self.project, self.sd))
        return deploy.snapshot("sample", source)

    def test_live_rebuild_rejects_bad_checksum_and_recovers(self):
        self.make_sd()
        args = SimpleNamespace(force=True, window=16, block_size=1280)
        messages = queue.Queue()
        with patch.object(netboot, "ROOT", self.root), patch.object(netboot.tqdm, "write", messages.put):
            with netboot.watch_build("sample", self.project, bytes(32), args) as latest:
                original = latest()
                with netboot.build_lock(self.project):
                    fat("mcopy", self.fat, "-o", "-", "::app", data=b"updated firmware")
                self.assertIn("checksum", messages.get(timeout=5))
                self.assertIs(latest(), original)
                self.assertEqual(fat("mcopy", self.cache / "boot.img", "::app", "-"), APP)
                with netboot.build_lock(self.project):
                    self.sign()
                self.assertIn("Reloaded sample", messages.get(timeout=5))
                updated = latest()
                self.assertNotEqual(updated.build, original.build)
                self.assertEqual((updated.force, updated.window, updated.block_size), (1, 16, 1280))
                self.assertEqual(fat("mcopy", self.cache / "boot.img", "::app", "-"), b"updated firmware")

    def test_server_uses_existing_card_key(self):
        self.make_sd()
        keyfile = self.root / "build/netboot/work/netboot.key"
        keyfile.parent.mkdir(parents=True)
        keyfile.write_bytes(bytes(range(32)))
        with (patch.object(netboot, "ROOT", self.root),
              patch.object(netboot.sys, "argv", ["netboot.py", "sample"]),
              patch.object(netboot, "local_network", return_value=None),
              patch.object(deploy, "serve") as serve,
              patch.object(netboot, "watch_build") as watch):
            netboot.main()
            self.assertEqual(watch.call_args.args[2], bytes(range(32)))
            self.assertEqual(watch.call_args.args[3].block_size, 1344)
            serve.assert_called_once()

    def test_server_requires_card_key_before_serving(self):
        self.make_sd()
        with (patch.object(netboot, "ROOT", self.root),
              patch.object(netboot.sys, "argv", ["netboot.py", "sample"]),
              patch.object(netboot.sys, "stderr", io.StringIO()) as errors,
              patch.object(deploy, "serve") as serve):
            with self.assertRaises(SystemExit):
                netboot.main()
            self.assertIn("Build the WKUP card first", errors.getvalue())
            serve.assert_not_called()

    def test_rtos_cache_and_deterministic_fat(self):
        self.make_sd()
        desc, parts = self.prepare()
        loader, spl, uboot, boot, root = parts
        self.assertEqual((loader, spl, uboot, root), (LOADER, b"", b"", b""))
        self.assertEqual(len(boot) % 512, 0)
        self.assertLess(len(boot), 2 << 20)
        self.assertEqual(struct.unpack_from("<II", boot, 28), (81920, 131072))
        self.assertEqual(boot[82:90], b"FAT32   ")
        volume = self.cache / "boot.img"
        self.assertEqual(fat("mcopy", volume, "::app", "-"), APP)
        self.assertEqual(fat("mcopy", volume, "::assets/Extra File.txt", "-"), b"extra")
        self.assertNotIn(b"tiboot3.bin", fat("mdir", volume, "-b", "::").lower())
        # A cache hit must work even when no FAT tools are available.
        with patch.object(image, "_tool", side_effect=AssertionError("unnecessary repack")):
            self.assertEqual(self.prepare(), (desc, parts))
        volume.write_bytes(b"damaged")
        self.assertEqual(self.prepare(), (desc, parts))
        self.assertEqual(volume.read_bytes(), boot)
        with patch.object(image, "CONVERTER_VERSION", 99):
            self.assertEqual(self.prepare(), (desc, parts))
            self.assertIn("Converter version: 99", (self.cache / "build-info.txt").read_text())
        fat("mcopy", self.fat, "-o", "-", "::app", data=b"new app")
        self.sign()
        self.assertNotEqual(self.prepare()[0], desc)
        self.assertEqual(fat("mcopy", volume, "::app", "-"), b"new app")
        self.sd.unlink()
        self.assertNotIn("sample", deploy.bundles(self.root))

    def test_single_file_firmware_requires_explicit_marker_and_exact_contents(self):
        self.make_sd()
        marker = "Netboot payload: tiboot3.bin only\n"
        self.info.write_text(self.info.read_text() + marker)
        with self.assertRaisesRegex(ValueError, "only tiboot3.bin"):
            self.prepare()
        fat("mdel", self.fat, "::app", "::assets/Extra File.txt")
        fat("mrd", self.fat, "::assets")
        self.sign()
        with self.assertRaisesRegex(ValueError, "Unsupported SD image"):
            self.prepare()
        self.info.write_text(self.info.read_text() + marker)
        desc, parts = self.prepare()
        self.assertEqual(parts, (LOADER, b"", b"", b"", b""))
        self.assertFalse((self.cache / "boot.img").exists())
        with patch.object(image, "_tool", side_effect=AssertionError("unnecessary repack")):
            self.assertEqual(self.prepare(), (desc, parts))
        self.make_sd(linux=True)
        self.info.write_text(self.info.read_text() + marker)
        with self.assertRaisesRegex(ValueError, "Linux root"):
            self.prepare()

    def test_linux_preserves_raw_and_ext4_and_only_edits_deployment_config(self):
        self.make_sd(linux=True)
        fat("mcopy", self.fat, "-", "::uEnv.txt", data=b"custom=on\nuenvcmd=old\n")
        self.sign()
        before = self.sd.read_bytes()
        desc, parts = self.prepare()
        self.assertEqual(parts[:3], (LOADER, b"spl", b"uboot"))
        self.assertEqual(parts[4], before[self.root_offset:])
        self.assertEqual(self.sd.read_bytes(), before)
        self.assertEqual((self.cache / "boot.img").read_bytes(), parts[3])
        volume = self.cache / "boot.img"
        for name in ("Image", "board.dtb"):
            self.assertEqual(fat("mcopy", volume, "::" + name, "-"), fat("mcopy", self.fat, "::" + name, "-"))
        cfg = fat("mcopy", volume, "::extlinux/extlinux.conf", "-")
        self.assertIn(b"root=PARTUUID=bee16704-02", cfg)
        self.assertIn(b"systemd.wants=systemd-growfs-root.service", cfg)
        env = fat("mcopy", volume, "::uEnv.txt", "-")
        self.assertIn(b"custom=on\n", env)
        self.assertIn(b"bootargs=earlycon=ns16550a,mmio32,0x02800000 console=ttyS2,1000000n8 "
                      b"root=PARTUUID=bee16704-02", env)
        self.assertIn(b"uenvcmd=fatload mmc 1:1 ${kernel_addr_r} /Image && "
                      b"fatload mmc 1:1 ${fdt_addr_r} /board.dtb && booti ${kernel_addr_r} - ${fdt_addr_r}", env)
        self.assertEqual(self.prepare(), (desc, parts))
        fat("mcopy", self.fat, "-", "::app", data=APP)
        self.sign()
        with self.assertRaisesRegex(ValueError, "Ambiguous"):
            self.prepare()
        self.assertEqual(deploy.snapshot("sample", self.cache), (desc, parts))

    def test_linux_projects_keep_jst_console_on_netboot(self):
        for project in ("base-linux", "r5-hello", "debian-linux"):
            with self.subTest(project=project):
                config = (deploy.HERE.parent / project / "boot/extlinux/extlinux.conf").read_bytes()
                env = deploy.linux_env(b"", deploy.linux_config(config))
                args = env.splitlines()[0].removeprefix(b"bootargs=").split()
                self.assertIn(b"earlycon=ns16550a,mmio32,0x02800000", args)
                self.assertIn(b"console=ttyS2,1000000n8", args)

    def test_linux_direct_boot_selects_default_and_preserves_other_variables(self):
        config = deploy.linux_config(
            b"DEFAULT main\r\nLABEL old\r\n  LINUX /old\r\n  FDT /old.dtb\r\n"
            b"  APPEND root=PARTUUID=01234567-02 ro\r\n"
            b"LABEL main\r\n  KERNEL /linux/Image\r\n  FDT /dt/board.dtb\r\n"
            b"  APPEND console=ttyS2,1000000n8 root=PARTUUID=01234567-02 rw\r\n")
        env = deploy.linux_env(b"custom=on\nbootargs=stale\nuenvcmd=old\n", config)
        self.assertEqual(env.splitlines(), [
            b"custom=on",
            b"bootargs=console=ttyS2,1000000n8 root=PARTUUID=bee16704-02 rw systemd.wants=systemd-growfs-root.service",
            b"uenvcmd=fatload mmc 1:1 ${kernel_addr_r} /linux/Image && "
            b"fatload mmc 1:1 ${fdt_addr_r} /dt/board.dtb && booti ${kernel_addr_r} - ${fdt_addr_r}",
        ])
        for invalid in (config.replace(b"DEFAULT main", b"DEFAULT unknown"),
                        config.replace(b"/linux/Image", b"/Image;reset"),
                        config + b"  INITRD /initramfs\n"):
            with self.assertRaises(ValueError):
                deploy.linux_env(b"", invalid)

    def test_unverified_image_cannot_use_or_replace_cache(self):
        self.make_sd()
        before = self.prepare()
        info = self.info.read_text()
        for invalid in ("", info * 2, "0" * 64 + "  sd.img\n"):
            self.info.write_text(invalid)
            with self.assertRaisesRegex(ValueError, "checksum"):
                self.prepare()
        self.info.write_text(info)
        with self.sd.open("r+b") as disk:
            disk.seek(32)
            disk.write(b"changed")
        with self.assertRaisesRegex(ValueError, "checksum"):
            self.prepare()
        self.assertEqual(deploy.snapshot("sample", self.cache), before)

    def test_reject_invalid_partitions(self):
        self.make_sd(linux=True)
        with self.sd.open("r+b") as disk:
            for offset, data in [(510, b"\0\0"), (450, b"\xee"), (470, struct.pack("<I", 4096)),
                                 (474, struct.pack("<I", 32769)), (482, b"\x83"),
                                 (self.root_offset + 1080, b"\0\0")]:
                with self.subTest(offset=offset):
                    disk.seek(offset)
                    original = disk.read(len(data))
                    disk.seek(offset)
                    disk.write(data)
                    disk.flush()
                    self.sign()
                    with self.assertRaises(ValueError):
                        self.prepare()
                    self.assertFalse(self.cache.exists())
                    disk.seek(offset)
                    disk.write(original)

    def test_reject_missing_or_oversized_payloads(self):
        self.make_sd(linux=True)
        fat("mcopy", self.fat, "-o", "-", "::board.dtb", data=b"")
        self.sign()
        with self.assertRaisesRegex(ValueError, "board.dtb"):
            self.prepare()
        fat("mcopy", self.fat, "-o", "-", "::tispl.bin", data=bytes(deploy.LIMITS["tispl.bin"] + 1))
        self.sign()
        with self.assertRaisesRegex(ValueError, "tispl.bin"):
            self.prepare()
        self.assertFalse(self.cache.exists())
