"""Exercise Boot Manager updates on an unmounted, file-backed card."""

import hashlib
import io
import mmap
import os
import struct
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch

import flash
from projects.netboot import deploy


@unittest.skipUnless(flash.NETBOOT.is_file(), "build netboot first")
class BootManagerFlashTests(unittest.TestCase):
    def setUp(self):
        self.source = self.enterContext(flash.NETBOOT.open("rb"))
        self.disk = self.enterContext(tempfile.TemporaryFile())
        self.output = self.enterContext(redirect_stdout(io.StringIO()))
        self.enterContext(redirect_stderr(io.StringIO()))
        self.layout = flash.NetbootLayout.load()
        self.start = deploy.LAYOUT["FAT_LBA"] * 512
        self.stop = deploy.LAYOUT["PROJECT_LBA"] * 512
        self.size = os.fstat(self.source.fileno()).st_size + 8 * flash.MIB
        self.card = flash.Card("test-card", self.size, "test", 1)
        self.disk.truncate(self.size)
        # Expand P2 as on a provisioned card, with distinctive data on both
        # sides of P3, in the raw slots, and at the far end of the rootfs.
        mbr = bytearray(flash.read_sector(self.source, 0))
        struct.pack_into("<I", mbr, 474, self.size // 512 - deploy.LAYOUT["ROOT_LBA"])
        self.disk.write(mbr)
        self.put(self.start, flash.read_sector(self.source, deploy.LAYOUT["FAT_LBA"]))
        for label in ("TISPL_LBA", "UBOOT_LBA", "RAW_LBA", "LOCAL_LBA", "PROJECT_LBA", "ROOT_LBA"):
            self.put(deploy.LAYOUT[label] * 512, label.encode())
        self.put(self.start - 1, b"A")
        self.put(self.stop - 1, b"B")
        self.put(self.size - 1, b"C")
        self.record("META0", 4, "base-linux")
        self.record("META1", 5, "debian-linux")

    def put(self, offset, data):
        self.disk.seek(offset)
        self.disk.write(data)

    def record(self, key, generation, name, state=1, magic=b"BYAI-r04"):
        manifest = deploy.manifest(name, {"tiboot3.bin": b"\x30\x82" + bytes(510)})
        body = (struct.pack("<8sII", magic, generation, state) + manifest).ljust(480, b"\0")
        self.put(deploy.LAYOUT[key] * 512, body + hashlib.sha256(body).digest())

    def update(self):
        return flash.write_image(self.source, self.disk, self.card, netboot=True, update_only=True)

    def test_only_p3_is_written_and_verified(self):
        self.disk.flush()
        with mmap.mmap(self.disk.fileno(), 0, access=mmap.ACCESS_READ) as card:
            def outside():
                return (hashlib.sha256(memoryview(card)[:self.start]).digest(),
                        hashlib.sha256(memoryview(card)[self.stop:]).digest())

            before = outside()
            write = self.disk.write

            def bounded_write(data):
                self.assertGreaterEqual(self.disk.tell(), self.start)
                self.assertLessEqual(self.disk.tell() + len(data), self.stop)
                return write(data)

            with patch.object(self.disk, "write", bounded_write):
                self.assertEqual(self.update(), 32 * flash.MIB)
            self.assertEqual(os.fstat(self.disk.fileno()).st_size, self.size)
            self.assertEqual(outside(), before)
            self.source.seek(self.start)
            self.assertEqual(card[self.start:self.stop], self.source.read(self.stop - self.start))
            self.assertEqual(self.layout.installed_project(self.disk, self.size), "debian-linux")
            self.assertIn("P3 verified", self.output.getvalue())

    def test_header_and_journal_validation(self):
        for pos in (440, 446, 454, 470, 474, 478, 482, 486, 490, 494, 510,
                    self.start + 11, self.start + 28, self.start + 32, self.start + 43, self.start + 510):
            with self.subTest(pos=pos):
                self.disk.seek(pos)
                old = self.disk.read(1)
                self.put(pos, bytes([old[0] ^ 1]))
                with self.assertRaises(flash.IncompatibleCard):
                    self.layout.installed_project(self.disk, self.size)
                self.put(pos, old)
        self.record("META0", 5, "other-project")
        with self.assertRaisesRegex(flash.IncompatibleCard, "Conflicting"):
            self.layout.installed_project(self.disk, self.size)
        self.record("META0", 6, "incomplete", state=0)
        self.assertIn("interrupted", self.layout.installed_project(self.disk, self.size))
        self.put(deploy.LAYOUT["META0"] * 512 + 480, bytes(32))
        self.assertEqual(self.layout.installed_project(self.disk, self.size), "debian-linux")
        self.record("META1", 5, "old", magic=b"BYAI-rec")
        with patch.object(self.disk, "write") as write:
            with self.assertRaisesRegex(flash.IncompatibleCard, "v4"):
                self.update()
            write.assert_not_called()

    def test_bad_template_and_readback_failure(self):
        with patch.object(hashlib, "file_digest", return_value=hashlib.sha256(b"wrong")):
            with self.assertRaisesRegex(RuntimeError, "Rebuild"), patch.object(self.disk, "write") as write:
                self.update()
            write.assert_not_called()
        write = self.disk.write

        def corrupt(data):
            return write(bytes([data[0] ^ 1]) + data[1:])

        with patch.object(self.disk, "write", corrupt), self.assertRaisesRegex(RuntimeError, "readback failed"):
            self.update()
        self.assertNotIn("P3 verified", self.output.getvalue())

    def test_menu_defaults_to_update_and_requires_confirmation_for_erasure(self):
        with patch("questionary.select") as select, patch("questionary.confirm") as confirm:
            select.return_value.unsafe_ask.return_value = "update"
            self.assertEqual(flash.choose_netboot_action(self.disk, self.card), "update")
            self.assertEqual(select.call_args.kwargs["choices"][0].value, "update")
            self.assertIn("Installed project: debian-linux", self.output.getvalue())
            select.return_value.unsafe_ask.return_value = "cancel"
            self.assertEqual(flash.choose_netboot_action(self.disk, self.card), "cancel")
            confirm.assert_not_called()
            select.return_value.unsafe_ask.return_value = "full"
            confirm.return_value.unsafe_ask.return_value = False
            self.assertEqual(flash.choose_netboot_action(self.disk, self.card), "cancel")
            self.assertFalse(confirm.call_args.kwargs["default"])
            confirm.return_value.unsafe_ask.return_value = True
            self.assertEqual(flash.choose_netboot_action(self.disk, self.card), "full")
            self.put(510, b"\0\0")
            select.reset_mock()
            confirm.return_value.unsafe_ask.return_value = False
            self.assertEqual(flash.choose_netboot_action(self.disk, self.card), "cancel")
            select.assert_not_called()

    def test_cancel_and_card_replacement_abort_before_writes(self):
        self.disk.flush()
        geometry = [struct.pack("=Q", self.card.sequence), struct.pack("=I", 512),
                    struct.pack("=Q", self.card.size)]
        with (patch.object(flash, "available_cards", return_value=[self.card]),
              patch.object(flash.os, "open", side_effect=lambda *args: os.dup(self.disk.fileno())) as opened,
              patch.object(flash.stat, "S_ISBLK", return_value=True),
              patch.object(flash.fcntl, "ioctl", side_effect=geometry * 2 + [struct.pack("=Q", 2)]),
              patch("questionary.select") as select, patch.object(flash, "write_image") as write):
            select.return_value.unsafe_ask.return_value = "cancel"
            flash.flash(flash.NETBOOT, self.card)
            opened.assert_called_once_with(self.card.path, os.O_RDWR | os.O_EXCL | os.O_NOFOLLOW)
            select.return_value.unsafe_ask.return_value = "update"
            with self.assertRaisesRegex(RuntimeError, "replaced"):
                flash.flash(flash.NETBOOT, self.card)
            write.assert_not_called()
