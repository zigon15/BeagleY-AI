"""Exercise the firmware against a copy-on-write card and an in-memory LAN.

Run after ./projects/netboot/build.py sd, with the J722S SDK installed.
Build r5-freertos-dsp as well to exercise a complete standalone image conversion.
"""

import ctypes as ct
import hashlib
import hmac
import io
import ipaddress
import mmap
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
from collections import deque
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

import flash
from projects.netboot import deploy, image, partitions

ROOT = deploy.HERE.parents[1]
BUILD = ROOT / "build/netboot"
IMAGE = BUILD / "sd/sd.img"
SRC = deploy.HERE / "src/bootstrap"
LAYOUT = deploy.LAYOUT
MCOPY = shutil.which("mcopy") or ROOT / "sdk/mtools/usr/bin/mcopy"
CLIENT = b"\xc0\xa8\x44\x22"
HOST = ipaddress.IPv4Address(deploy.SERVER).packed
MAC = b"\x02\x03\x04\x05\x06\x07"
BOARD = b"\x02\x03\x04\x05\x06\x08"


def checksum(data):
    data += bytes(len(data) % 2)
    total = sum(n for n, in struct.iter_unpack("!H", data))
    while total > 65535:
        total = (total & 65535) + (total >> 16)
    return 65535 - total


def datagram(src, dst, body):
    udp = struct.pack("!4H", src, dst, len(body) + 8, 0) + body
    check = checksum(HOST + CLIENT + struct.pack("!HH", 17, len(udp)) + udp)
    udp = udp[:6] + struct.pack("!H", check or 65535) + body
    ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, len(udp) + 20, 0, 0, 64, 17, 0, HOST, CLIENT)
    return BOARD + MAC + b"\x08\x00" + ip[:10] + struct.pack("!H", checksum(ip)) + ip[12:] + udp


@unittest.skipUnless(IMAGE.is_file(), "build the netboot SD image first")
class DeploymentHarness(unittest.TestCase):
    freertos = False

    @classmethod
    def setUpClass(cls):
        crypto = next((ROOT / "sdk").glob("ti-processor-sdk-rtos-*/mcu_plus_sdk*/source/networking/mbedtls_library/mbedtls"))
        sdk_source = crypto.parents[2]
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        lib = Path(tmp.name) / "update.so"
        rtos = deploy.HERE / "src/rtos"
        tests = deploy.HERE / "tests"
        extra = (["-pthread", "-DNETBOOT_RTOS", "-DHOST_PIPELINE", "-I", rtos,
                  "-I", tests, rtos / "pipeline.c", rtos / "menu.c", tests / "sim.c"]
                 if cls.freertos else [])
        # Only the hardware interfaces are replaced. Packet parsing,
        # authentication, installation and UART formatting use the target C code.
        subprocess.run([
            "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Werror", "-I", SRC,
            "-idirafter", BUILD / "work/obj/a", "-I", crypto / "include", "-I", sdk_source,
            "-I", ROOT / "src/sa3ul", "-DSA3UL_BOOT",
            "-DPRINTF_DISABLE_SUPPORT_FLOAT", "-DPRINTF_DISABLE_SUPPORT_EXPONENTIAL",
            sdk_source / "kernel/nortos/dpl/common/printf.c", SRC / "progress.c",
            '-DMBEDTLS_CONFIG_FILE="sha_config.h"', crypto / "library/sha256.c",
            crypto / "library/platform_util.c", tests / "readback.c", SRC / "accelerator.c",
            ROOT / "src/sa3ul/sa3ul.c", tests / "netboot_sa3ul.c",
            *extra, "-o", lib, "-x", "c", "-",
        ], check=True, text=True, input=r"""
#include "update.h"
#include "ethernet.h"
#include <string.h>
void (*capture)(const char *);
void putchar_(char c) {}
void progress_write(const char *s) { capture(s); }
TransferProgress display;
void check_sd_buffer(const void *ptr, bool writing);
_Atomic uint32_t now;
uint32_t milliseconds(void) { return now++; }
uint64_t microseconds(void) { return (uint64_t)now * 1000U; }
_Atomic uint32_t ticks;
uint32_t write_ms;
uint32_t profile_clock_mhz(void) { return 800; }
uint32_t cycle_count(void) { return ticks += 800; }
unsigned bad_ram;
void sram_sync(void *p, uint32_t n) { if (bad_ram) ((uint8_t *)p)[n-1] ^= 1; }
bool no_link;
bool ethernet_open(uint8_t mac[6]) {
    memcpy(mac,"\2\3\4\5\6\10",6);
    report_log('I', "MAC: 02:03:04:05:06:08");
    if (no_link) report_log('E', "Link timeout");
    return !no_link;
}
void ethernet_close(void) {}
bool (*io)(bool, unsigned, void*, unsigned);
unsigned dma_polls;
static void poll(unsigned n) {
    if (n > 1)
        for (unsigned i = 0; i < dma_polls; ++i) netboot_sd_poll();
}
bool card_read(uint32_t l, void *p, uint32_t n) {
    check_sd_buffer(p, false);
    poll(n);
    return io(false,l,p,n);
}
bool card_write(uint32_t l, const void *p, uint32_t n) {
    check_sd_buffer(p, true);
    poll(n);
    if (n > 1) now += write_ms;
    return card_write_allowed(l, n) && io(true,l,(void *)p,n);
}
unsigned (*wire)(void *, unsigned);
uint32_t rx_status;
unsigned ethernet_receive(const uint8_t **p, bool *udpVerified) {
    static uint8_t frame[FRAME_SIZE] __attribute__((aligned(128)));
    memset(frame, 0xa5, sizeof(frame)); /* returning a descriptor invalidates the last frame */
    *p = frame + RX_PAD;
    unsigned n = wire(frame + RX_PAD,0);
    *udpVerified = n && cpswVerified(0x61000000U | n, rx_status);
    return n;
}
bool ethernet_send(uint8_t p[FRAME_SIZE], unsigned n) { return wire(p,n); }
bool ethernet_request(const uint8_t *p, unsigned n) { return wire((void *)p,n); }
#include "network.c"
bool rx_verified(uint32_t info, uint32_t status) {
    return cpswVerified(info, status);
}
unsigned parse_dhcp(const uint8_t *data, unsigned n, uint32_t status) {
    rx = data;
    memcpy(mac, data, 6);
    return parse_frame(true, n, cpswVerified(0x61000000U | n, status));
}
#ifndef NETBOOT_RTOS
/* Exercise the production receiver on a specific chunk after DHCP and
 * manifest validation, without simulating millions of earlier packets. */
bool fetch_tail(uint64_t offset, uint32_t bytes) {
    return fetch_artifact(SLOTS - 1, offset, transfer_buffer(0), bytes);
}
#endif
""")
        cls.libpath = lib
        cls.lib = ct.CDLL(str(lib))
        cls.lib.layout_ok.argtypes = (ct.c_uint32,)
        cls.lib.manifest_valid.argtypes = (ct.c_char_p,)
        cls.lib.manifest_valid.restype = ct.c_bool
        if not cls.freertos:
            cls.lib.fetch_tail.argtypes = (ct.c_uint64, ct.c_uint32)
            cls.lib.fetch_tail.restype = ct.c_bool
        cls.lib.transfer_buffer.restype = ct.c_void_p
        cls.lib.progress_begin.argtypes = (ct.c_void_p, ct.c_char_p, ct.c_char_p, ct.c_uint64)
        cls.lib.progress_advance.argtypes = (ct.c_void_p, ct.c_uint64)
        cls.lib.progress_verifying.argtypes = (ct.c_void_p, ct.c_bool)
        cls.lib.card_write_allowed.argtypes = (ct.c_uint32, ct.c_uint32)
        for name in ("network_update", "network_benchmark", "network_benchmark_plain", "test_transfer_buffers", "boot_verified",
                     "restore_local", "layout_ok", "cached", "card_write_allowed", "sd_write_benchmark"):
            getattr(cls.lib, name).restype = ct.c_bool
        if cls.freertos:
            cls.lib.network_sd_benchmark.restype = ct.c_bool
            cls.lib.network_sd_loop.restype = ct.c_bool
            cls.lib.showBootMenu.argtypes = (ct.c_char_p, ct.c_bool)
        cls.key = deploy.read_key(BUILD / "work/netboot.key")
        cls.options = deploy.bundles(ROOT)

    def setUp(self):
        if self._testMethodName.startswith("test_accelerator_"):
            # A new firmware boot resets quarantined DMA and validation state.
            path = self.libpath.with_name(self._testMethodName + ".so")
            shutil.copyfile(self.libpath, path)
            self.lib = ct.CDLL(str(path))
            for name in ("network_update", "network_benchmark", "layout_ok",
                         "test_transfer_buffers", "cached", "accelerate_readback"):
                getattr(self.lib, name).restype = ct.c_bool
            self.lib.accelerate_readback.argtypes = (ct.c_uint64,)
            self.sa = ct.c_uint.in_dll(self.lib, "simulation")
            self.sa.value = 1
        with IMAGE.open("rb") as file:
            self.card = mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_COPY)
        self.addCleanup(self.card.close)
        self.writes = []
        self.reads = []
        self.fail_write_lba = None
        self.limit = None
        self.read_fault = None
        self.probe_arp = False
        self.arp_replies = 0
        self.corrupt_lba = None
        self.error = None
        self.frames = deque()
        self.requests = []
        self.force = False
        self.window = deploy.DEFAULT_WINDOW
        self.payload = 1024
        self.transfer = None
        self.mutate = None
        self.drop_positions = set()
        self.duplicate = False
        self.silence = False
        self.peak = 0
        self.versions = []
        self.malformed = False
        self.invalid_flags = None
        self.drop = False
        self.bad_tag = False
        self.uart = []
        self.capture = ct.CFUNCTYPE(None, ct.c_char_p)(self.uart.append)
        self.io = ct.CFUNCTYPE(ct.c_bool, ct.c_bool, ct.c_uint, ct.c_void_p, ct.c_uint)(self.disk)
        self.wire = ct.CFUNCTYPE(ct.c_uint, ct.c_void_p, ct.c_uint)(self.frame)
        for symbol, callback in (("io", self.io), ("wire", self.wire), ("capture", self.capture)):
            ct.c_void_p.in_dll(self.lib, symbol).value = ct.cast(callback, ct.c_void_p).value
        self.assertTrue(self.lib.layout_ok(len(self.card) // 512))
        self.assertTrue(self.lib.test_transfer_buffers())
        self.polls = ct.c_uint.in_dll(self.lib, "dma_polls")
        self.polls.value = 1
        # Exercise the fast path with the FreeRTOS pipeline; keep the
        # synchronous harness on the software checksum path.
        ct.c_uint32.in_dll(self.lib, "rx_status").value = 0x10ffff if self.freertos else 0

    def disk(self, write, lba, ptr, blocks):
        start, stop = lba * 512, (lba + blocks) * 512
        if stop > len(self.card) or not blocks:
            self.error = "out-of-bounds SD access"
            return False
        if write:
            if self.limit == len(self.writes) or self.fail_write_lba == lba:
                return False
            self.writes.append((lba, blocks))
            self.card[start:stop] = ct.string_at(ptr, stop - start)
            if lba == self.corrupt_lba:
                self.card[start + 100] ^= 1
        else:
            self.reads.append((lba, blocks))
            if lba == self.read_fault:
                return False
            if self.probe_arp and lba == LAYOUT["ROOT_LBA"]:
                self.frames.append(BOARD + MAC + bytes.fromhex("08060001080006040001") +
                                   MAC + HOST + bytes(6) + CLIENT)
                self.probe_arp = False
            ct.memmove(ptr, self.card[start:stop], stop - start)
        return True

    def frame(self, ptr, length):
        try:
            if not length:
                if not self.frames:
                    return 0
                frame = self.frames.popleft()
                ct.memmove(ptr, frame, len(frame))
                return len(frame)
            frame = ct.string_at(ptr, length)
            if frame[12:14] == b"\x08\x06":
                if frame[20:22] == b"\0\2":
                    self.assertEqual(frame[22:], BOARD + CLIENT + MAC + HOST)
                    self.arp_replies += 1
                else:
                    self.frames.append(BOARD + MAC + frame[12:20] + b"\0\2" + MAC + HOST + BOARD + CLIENT)
                return 1
            self.assertEqual(checksum(frame[14:34]), 0)
            self.assertEqual(checksum(frame[26:34] + b"\0\x11" + frame[38:40] + frame[34:]), 0)
            src, dst = struct.unpack_from("!HH", frame, 34)
            body = frame[42:]
            if dst == 67:
                reply = bytearray(body[:240])
                reply[0] = 2
                reply[16:20] = CLIENT
                reply.extend(bytes([53, 1, {1: 2, 3: 5}[body[242]], 54, 4]) + HOST + b"\xff")
                self.frames.append(datagram(dst, src, reply))
            else:
                self.assertEqual(dst, deploy.PORT)
                self.assertTrue(hmac.compare_digest(body[-32:], hmac.digest(self.key, body[:-32], "sha256")))
                magic, session, op, identifier, pos, mask = deploy.HEADER.unpack_from(body)
                self.versions.append(magic)
                self.requests.append((op, pos, mask))
                self.assertEqual(magic, b"BYQ5" if op & deploy.GRANT else b"BYQ4")
                replies = list(deploy.replies(body, self.key, self.desc, self.parts, self.force,
                                              self.window, self.payload, transfer=self.transfer))
                op &= ~deploy.GRANT
                if not op and replies:
                    self.transfer = deploy.TransferProgress(session, deploy.HEADER.unpack_from(replies[0])[-1])
                if op == 1 and self.drop:
                    replies.pop(1)
                    self.drop = False
                for data in reversed(replies):
                    if not op and self.invalid_flags is not None:
                        header = deploy.HEADER.pack(b"BYR4", session, 0, self.desc[-32:], 0, self.invalid_flags)
                        data = header + self.desc + hmac.digest(self.key, header + self.desc, "sha256")
                    if 1 <= op <= 5 or op == deploy.P4_OP:
                        address = deploy.HEADER.unpack_from(data)[4]
                        if self.malformed and address == 0:
                            # A valid MAC cannot excuse a stale, truncated or misaligned frame.
                            reply, _, _, build, _, _ = deploy.HEADER.unpack_from(data)
                            payload = data[deploy.HEADER.size:-32]
                            for sid, image_id, offset, body_data in (
                                    (session ^ 1, build, 0, payload), (session, bytes(32), 0, payload),
                                    (session, build, 1, payload), (session, build, 0, payload[:-1])):
                                header = deploy.HEADER.pack(reply, sid, op, image_id, offset, 0)
                                pkt = header + body_data
                                self.frames.append(datagram(dst, src, pkt + hmac.digest(self.key, pkt, "sha256")))
                            self.malformed = False
                            tag = deploy.HEADER.size + 32
                            data = data[:tag] + bytes([data[tag] ^ 1]) + data[tag + 1:]
                        if self.silence:
                            continue
                        if address in self.drop_positions:
                            self.drop_positions.remove(address)
                            continue
                        if self.mutate:
                            data = self.mutate(op, address, data)
                        if self.duplicate:
                            self.frames.append(datagram(dst, src, data))
                            self.duplicate = False
                    if self.bad_tag:
                        data = data[:-1] + bytes([data[-1] ^ 1])
                    self.frames.append(datagram(dst, src, data))
                self.peak = max(self.peak, len(self.frames))
            return 1
        except Exception as error:
            self.error = error
            return 0

    def network(self):
        ok = self.lib.network_update()
        self.assertIsNone(self.error)
        return ok

    def cache(self):
        desc = ct.create_string_buffer(344)
        if not self.lib.cached(desc):
            return None
        return desc.raw if desc.raw.startswith(b"BYAI-v06") else desc.raw[:deploy.MANIFEST_SIZE]

    def custom_target(self, name="scope", boot_mib=96, data=b"D", boot=b"app", keep=True):
        spec, _ = partitions.parse({"partitions": [
            {"number": 1, "filesystem": "fat32", "size_mib": boot_mib},
            {"number": 2, "filesystem": "raw", "size_mib": 8,
             "update": "preserve" if keep else "replace"},
            {"number": 4, "filesystem": "raw", "size_mib": "remaining"},
        ]})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"boot.img"
            image._make_fat(path, {"app": boot}, boot_mib*2048)
            volume = path.read_bytes()
        _, loaders = deploy.snapshot("netboot", self.options["netboot"][1])
        self.parts = (loaders[0], b"", b"", volume, data*8192, b"P"*16384)
        self.desc = deploy.project_manifest(name,self.parts,spec)

    @property
    def console(self):
        return b"".join(self.uart).decode("ascii")


class ManagerDeploymentTests(DeploymentHarness):
    @unittest.skipUnless((ROOT / "build/r5-freertos-hdmi/sd/stage/data/models.bin").is_file(),
                         "build the HDMI model volume first")
    def test_hdmi_install_and_manager_only_update(self):
        name = "r5-freertos-hdmi"
        sd = ROOT / "build" / name / "sd"
        blocks = 62333952
        with tempfile.NamedTemporaryFile() as disk:
            disk.truncate(blocks*512)
            disk.write(self.card[:40<<20])
            disk.flush()
            self.card = mmap.mmap(disk.fileno(),0)
            self.addCleanup(self.card.close)
            struct.pack_into("<I",self.card,474,blocks-LAYOUT["ROOT_LBA"])
            self.assertTrue(self.lib.layout_ok(blocks))
            with redirect_stdout(io.StringIO()):
                desc, parts = deploy.snapshot(name,sd/"sd.img")
            server = deploy.Responder(self.key,desc,parts,False).for_card(blocks)
            self.desc, self.parts = server.desc,server.parts
            self.payload = 1344
            self.assertTrue(self.network(),self.console)
            self.assertEqual(self.cache(),self.desc)
            self.assertEqual(struct.unpack_from("<II",self.card,470),(296*2048,blocks-296*2048))
            self.assertTrue(self.lib.layout_ok(blocks))
            self.assertEqual(flash.NetbootLayout.load().installed_project(disk,blocks*512),name)
            # Exercise the privileged flasher's exclusive P3 path on a sparse
            # regular file. Simulate a different manager payload after the BPB.
            self.card[9<<20] ^= 1
            before = self.card[:8<<20]
            card = flash.Card(disk.name,blocks*512,"simulation",1)
            with IMAGE.open("rb") as source, redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(flash.write_image(source,disk,card,netboot=True,update_only=True),32<<20)
            self.assertEqual(self.card[:8<<20],before)
            self.assertEqual(self.cache(),self.desc)
            for mib, filename, staged in [(40,"app","boot/app"),(296,"models.bin","data/models.bin")]:
                contents = subprocess.check_output([MCOPY,"-i",f"{disk.name}@@{mib<<20}",f"::{filename}","-"])
                self.assertEqual(contents,(sd/"stage"/staged).read_bytes())

    def test_custom_pipeline_install(self):
        self.custom_target()
        self.assertTrue(self.network(),self.console)
        self.assertEqual(self.cache(),self.desc)
        self.assertEqual(self.card[(144<<20):(144<<20)+16384],self.parts[-1])
        self.assertEqual(self.requests[0][1],len(self.card)//512)
        self.assertTrue(self.lib.layout_ok(len(self.card)//512))
        self.assertFalse(self.lib.card_write_allowed(0,1))
        self.lib.sd_verify_benchmark.restype = ct.c_bool
        self.reads.clear()
        self.assertFalse(self.lib.sd_verify_benchmark())  # 64 MiB would cross into P4
        self.assertFalse(self.reads)
        self.sample.value = 8
        self.assertTrue(self.lib.sd_verify_benchmark())
        self.assertEqual(self.reads[0][0], 136*2048)
        self.assertTrue(all(136*2048 <= lba < lba+n <= 144*2048 for lba,n in self.reads))

    freertos = True

    def setUp(self):
        super().setUp()
        self.large = ct.c_bool.in_dll(self.lib, "largeBursts")
        self.stream = ct.c_bool.in_dll(self.lib, "useStream")
        self.stream.value = True
        self.depth = ct.c_uint.in_dll(self.lib, "inflight")
        self.write_kib = ct.c_uint.in_dll(self.lib, "writeKiB")
        self.sample = ct.c_uint.in_dll(self.lib, "sampleMiB")
        self.depth.value, self.write_kib.value, self.sample.value = 8, 504, 64
        self.assertTrue(self.large.value)
        self.addCleanup(setattr, self.large, "value", True)
        ct.c_uint.in_dll(self.lib, "simulation").value = 1
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])

    def test_cpsw_requires_complete_descriptor_and_unambiguous_udp_status(self):
        verified = self.lib.rx_verified
        verified.argtypes = (ct.c_uint32, ct.c_uint32)
        verified.restype = ct.c_bool
        info, status = 0x61000000 | 1442, 0x10ffff
        self.assertTrue(verified(info, status))
        for bit in range(22, 32):
            self.assertFalse(verified(info ^ (1 << bit), status))
        for bit in range(32):
            self.assertFalse(verified(info, status ^ (1 << bit)))

    def test_udp_fallback_and_header_checks(self):
        parse = self.lib.parse_dhcp
        parse.argtypes = (ct.c_char_p, ct.c_uint, ct.c_uint32)
        payload = b"odd-length UDP body"
        good = datagram(67, 68, payload)
        bad = good[:-1] + bytes([good[-1] ^ 1])
        # Simulate a successful completion followed by missing, partial,
        # fragmented, TCP or error status on a recycled descriptor.
        self.assertEqual(parse(good, len(good), 0x10ffff), len(payload))
        for status in (0, 0x100000, 0x12ffff, 0x14ffff, 0x11ffff):
            self.assertEqual(parse(bad, len(bad), status), 0)
            self.assertEqual(parse(good, len(good), status), len(payload))
        wrong_port = datagram(67, 69, payload)
        bad_ip = good[:24] + bytes([good[24] ^ 1]) + good[25:]
        self.assertEqual(parse(wrong_port, len(wrong_port), 0x10ffff), 0)
        self.assertEqual(parse(bad_ip, len(bad_ip), 0x10ffff), 0)
        self.assertEqual(parse(good, len(good) - 1, 0x10ffff), 0)

    def test_boot_and_diagnostic_menus_are_plain_and_vertical(self):
        self.lib.showBootMenu(b"demo", True)
        self.assertIn("BeagleY-AI Boot Manager\r\n\r\nInstalled: demo\r\n", self.console)
        self.assertIn("Automatic network update in 3s...", self.console)
        self.assertEqual(re.findall(r"^  \[(\w+)\]", self.console, re.M),
                         ["Enter", "n", "l", "d", "c", "r"])
        self.uart.clear()
        self.lib.showBootMenu(b"demo", False)
        self.assertNotIn("Automatic", self.console)
        self.uart.clear()
        self.lib.showDiagnostics()
        self.assertEqual(re.findall(r"^  \[(\w+)\]", self.console, re.M),
                         list("123456aphswvVm"))
        self.lib.showCommands()
        self.assertIn("benchloop", self.console)
        self.assertIn("benchverify", self.console)
        self.assertNotIn("@", self.console)
        self.assertNotIn("-{I}", self.console)

    def test_setup_reports_and_errors_close_before_next_stage(self):
        no_link = ct.c_bool.in_dll(self.lib, "no_link")
        no_link.value = True
        self.addCleanup(setattr, no_link, "value", False)
        self.assertFalse(self.network())
        self.assertEqual(self.uart, [b"@TASK Starting Ethernet:\r\n-{I} MAC: 02:03:04:05:06:08\r\n"
                                     b"-{E} Link timeout\r\n-COMPLETE\r\n\r\n"])
        no_link.value = False
        self.uart.clear()
        self.bad_tag = True
        self.assertFalse(self.network())
        self.assertEqual(len(self.uart), 2)
        self.assertIn(b"-{I} DHCP: 192.168.68.34\r\n-{I} Server: 192.168.68.100:1070\r\n", self.uart[0])
        self.assertTrue(self.uart[1].startswith(b"@TASK Transfer configuration:\r\n"))
        self.assertTrue(self.uart[1].endswith(b"-{E} Manifest timeout\r\n-COMPLETE\r\n\r\n"))
        self.uart.clear()
        self.bad_tag = False
        self.assertTrue(self.network())
        for report in self.uart[:2]:
            self.assertTrue(report.endswith(b"-COMPLETE\r\n\r\n"))
            self.assertNotIn(b"@INFO", report)
        self.assertIn(b"-{I} Protocol: v5, SHA-256 + HMAC", self.uart[1])
        self.assertIn(b"-{I} SD write target: 504 KiB", self.uart[1])
        self.assertIn("@INFO Downloading netboot-alt\r\n", self.console)

    def test_manager_uses_permanent_pairing_and_keeps_recovery(self):
        self.payload = 1344
        # The test and recovery loaders are served over the network. Only
        # P3's generated layout may contain the permanent card key.
        for name in ("netboot", "netboot-alt"):
            self.desc, self.parts = deploy.snapshot(name, self.options[name][1])
            self.assertEqual(self.parts[1:], (b"",) * 4)
            self.assertNotIn(self.key, self.parts[0])
        self.assertTrue(self.network())
        self.assertEqual(self.cache(), self.desc)
        self.assertIn(b"BYQ5", self.versions)
        for lba, n in self.writes:
            self.assertTrue(lba in (LAYOUT["META0"], LAYOUT["META1"]) or
                            LAYOUT["RAW_LBA"] <= lba < lba + n <= LAYOUT["LOCAL_LBA"])
        self.assertTrue(self.lib.restore_local())

    def test_sa3ul_resource_route_matches_lab(self):
        # A simulated DMA endpoint cannot detect use of the wrong PSI-L
        # channel group. Check both board patches against the SDK RM table.
        cfg = next((ROOT / "sdk").glob(
            "ti-processor-sdk-rtos-*/mcu_plus_sdk*/source/drivers/sciclient/sciclient_default_boardcfg/j722s"))
        group = [(83, 8, 0x12), (134, 8, 0x18), (134, 8, 0x19),
                 (27, 1, 0x25), (20, 1, 0x2d), (35, 8, 0x2e), (21, 1, 0x2f), (35, 8, 0x30)]
        for project, linked in (("netboot", "sbl-net.bin"), ("r5-sha256", "sha.bin")):
            with self.subTest(project=project), tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp)
                shutil.copyfile(cfg / "boardcfg_sbldata_blob.bin", out / "sbl.bin")
                subprocess.run(["python3", ROOT / "projects" / project / "board/pktdma.py", cfg, out],
                               check=True)
                for filename in ("boardcfg_blob.bin", "boardcfg_sbldata_blob.bin", linked):
                    blob = (out / filename).read_bytes()
                    for start, count, subtype in group:
                        record = struct.pack("<HHHBB", start, count, (30 << 6) | subtype, 36, 0)
                        self.assertEqual(blob.count(record), 1, (filename, subtype))
                    # The second TX channel remains with the offline A53 host.
                    self.assertEqual(blob.count(struct.pack("<HHHBB", 28, 1, (30 << 6) | 0x26, 12, 0)), 1)

    def test_pipeline_bursts_cross_window_boundary(self):
        self.stream.value = False
        for enabled, burst in [(True, 32), (False, 16)]:
            self.large.value = enabled
            self.requests.clear()
            self.uart.clear()
            self.peak = 0
            self.assertTrue(self.lib.network_benchmark())
            self.assertIsNone(self.error)
            requests = [(pos, mask) for op, pos, mask in self.requests if op == 1]
            self.assertEqual(requests, [
                (pos, (1 << min(burst, (len(self.parts[0]) - pos + 1023) // 1024)) - 1)
                for pos in range(0, len(self.parts[0]), burst * 1024)])
            self.assertGreater(self.peak, 2 * 64)
            self.assertLessEqual(self.peak, 384)
            self.assertIn(f"first accepted packet: {len(requests)} bursts", self.console)
            self.assertIn("free buffer waits", self.console)
            self.assertIn("Worker overlap us", self.console)
            self.assertEqual(self.writes, [])

    def test_pipeline_prefetch_reordered_with_loss(self):
        self.stream.value = False
        # Hold the last packet of the first window until window two arrives.
        # Drop a packet in that second window and require smaller later bursts.
        self.drop_positions = {63 * 1024, 65 * 1024}
        self.assertTrue(self.network())
        self.assertIsNone(self.error)
        self.assertEqual(self.cache(), self.desc)
        data = [(pos, mask) for op, pos, mask in self.requests if op == 1]
        self.assertEqual(data[:3], [(i * 32768, 0xffffffff) for i in range(3)])
        self.assertIn((32768, 1 << 31), data)
        self.assertIn((65536, 2), data)
        self.assertTrue(all(mask.bit_count() <= 16 for _, mask in data[data.index((32768, 1 << 31)):]))

    def test_pipeline_scratch_verifies_restores_and_stays_in_range(self):
        first, end = LAYOUT["SCRATCH_LBA"], LAYOUT["FAT_LBA"]
        project = self.cache()
        self.parts = (*self.parts[:-1], bytes(range(256)) * 5000)
        self.desc = deploy.manifest("scratch", {"tiboot3.bin": self.parts[0], "rootfs.ext4": self.parts[-1]})
        for self.payload, self.window in [(1024, 64), (1344, 32), (1024, 8)]:
            self.writes.clear()
            self.uart.clear()
            before = self.card[first*512:end*512]
            self.assertTrue(self.lib.network_sd_benchmark())
            self.assertIsNone(self.error)
            self.assertTrue(self.writes)
            self.assertTrue(all(first <= lba < lba+n <= end for lba, n in self.writes))
            self.assertFalse(self.lib.card_write_allowed(first, 128))
            self.assertEqual(self.card[first*512:end*512], before)
            self.assertEqual(self.cache(), project)
            self.assertIn("Verification", self.console)
            self.assertIn("Scratch incl. restore", self.console)
            self.assertNotIn("Installation", self.console)
            self.assertEqual(self.requests[-1][0], deploy.BENCH_DONE)
            if self.payload == 1024 and self.window == 64:
                self.assertEqual(self.writes[:3], [(first, 896), (first+896, 896), (first+1792, 256)])
                self.assertTrue(self.lib.sd_write_benchmark())

    def test_pipeline_scratch_rejects_unknown_data_and_corrupt_readback(self):
        first = LAYOUT["SCRATCH_LBA"]
        self.card[first * 512 + 1] = 1
        self.assertFalse(self.lib.network_sd_benchmark())
        self.assertFalse(self.writes)
        self.card[first * 512 + 1] = 0
        self.corrupt_lba = first
        original_io = self.disk
        def corrupt_once(write, lba, ptr, blocks):
            ok = original_io(write, lba, ptr, blocks)
            if write:
                self.corrupt_lba = None
            return ok
        self.io = ct.CFUNCTYPE(ct.c_bool, ct.c_bool, ct.c_uint, ct.c_void_p, ct.c_uint)(corrupt_once)
        ct.c_void_p.in_dll(self.lib, "io").value = ct.cast(self.io, ct.c_void_p).value
        self.assertFalse(self.lib.network_sd_benchmark())
        self.assertIsNone(self.error)
        self.assertEqual(self.requests[-1][0], deploy.FAILED)
        self.assertFalse(self.lib.card_write_allowed(first, 128))
        self.assertEqual(self.card[first*512:LAYOUT["FAT_LBA"]*512], bytes(1 << 20))

    def test_pipeline_benchmark_no_writes(self):
        for self.payload, packets in [(1024, 64), (1280, 32), (1344, 32)]:
            self.uart.clear()
            self.assertTrue(self.lib.network_benchmark())
            self.assertIsNone(self.error)
            self.assertIn(f"{packets} x {self.payload}", self.console)
            self.assertEqual(self.writes, [])
            self.assertIn("0 software fallbacks", self.console)
            self.assertIn(b"BYQ5", self.versions)

    def test_ddr_rollover_and_bounded_credit(self):
        self.payload = 1344
        self.depth.value = 64
        # Two wraps of the 16 MiB payload ring, plus a partial final sector.
        data = bytes(range(251)) * 136000 + b"tail"
        self.parts = (*self.parts[:-1], data)
        self.desc = deploy.manifest("wrap", {"tiboot3.bin": self.parts[0], "rootfs.ext4": data})
        self.assertTrue(self.network())
        self.assertIsNone(self.error)
        self.assertEqual(self.cache(), self.desc)
        start = LAYOUT["ROOT_LBA"] * 512
        self.assertEqual(self.card[start:start+len(data)], data)
        grants = [n for op, pos, n in self.requests if op == deploy.GRANT + 5]
        self.assertEqual(max(grants), 12)
        self.assertLessEqual(self.peak, 384)
        self.assertIn((LAYOUT["ROOT_LBA"], 1008), self.writes)

    def test_ddr_aggregate_sizes(self):
        self.payload = 1344
        self.parts = (*self.parts[:-1], bytes(2 << 20))
        self.desc = deploy.manifest("sizes", {"tiboot3.bin": self.parts[0], "rootfs.ext4": self.parts[-1]})
        for kib in (42, 84, 126, 252, 504, 1008):
            self.write_kib.value = kib
            self.writes.clear()
            self.assertTrue(self.lib.network_sd_benchmark())
            self.assertIsNone(self.error)
            self.assertEqual(self.writes[0], (LAYOUT["SCRATCH_LBA"], kib * 2))
            self.assertTrue(all(LAYOUT["SCRATCH_LBA"] <= p < p+n <= LAYOUT["FAT_LBA"]
                                for p, n in self.writes))

    def test_ddr_scratch_loop_final_partial_pass_and_restoration(self):
        self.payload = 1344
        self.parts = (*self.parts[:-1], bytes(range(251)) * 17321)
        self.desc = deploy.manifest("loop", {"tiboot3.bin": self.parts[0], "rootfs.ext4": self.parts[-1]})
        start, end = LAYOUT["SCRATCH_LBA"], LAYOUT["FAT_LBA"]
        self.assertTrue(self.lib.network_sd_loop())
        self.assertIsNone(self.error)
        self.assertEqual(self.writes[:8], [(start, 1008), (start + 1008, 1008)] * 4)
        self.assertTrue(all(start <= p < p+n <= end for p, n in self.writes))
        self.assertEqual(self.card[start*512:end*512], bytes(1 << 20))
        self.assertFalse(self.lib.card_write_allowed(start, 128))

    def test_pipeline_install_and_selective_retry(self):
        self.drop_positions = {1024, 65*1024}
        self.duplicate = True
        self.assertTrue(self.network())
        self.assertFalse(self.drop_positions)
        self.assertEqual(self.cache(), self.desc)
        self.assertTrue(all(n <= 1008 for _, n in self.writes))
        self.assertIn("SA3UL: 5 windows", self.console)
        self.writes.clear()
        self.assertTrue(self.network())
        self.assertEqual(self.writes, [])

    def test_accelerator_whole_file_boundaries(self):
        self.force = True
        for size in (8191, 8192, 131072 + 241, (1 << 20) + 513, 2 << 20, (2 << 20) + 1,
                     (3 << 20) + 513, (4 << 20) - 1, 4 << 20, (4 << 20) + 1,
                     (4 << 20) + 240, (4 << 20) + 255, (4 << 20) + 256):
            with self.subTest(size=size):
                self.uart.clear()
                data = hashlib.shake_256(b"DDR").digest(size)
                self.parts = (*self.parts[:-1], data)
                self.desc = deploy.manifest("ddr", {"tiboot3.bin": self.parts[0], "rootfs.ext4": data})
                self.assertTrue(self.network())
                count = 2 if size >= 8192 else 1
                self.assertIn(f", {count} SD files", self.console)
                self.assertIn("0 software fallbacks", self.console)
                self.assertEqual(self.cache(), self.desc)
        self.assertGreater(ct.c_uint.in_dll(self.lib, "overlappedReads").value, 0)

    def test_accelerator_sd_verify_benchmark(self):
        self.lib.sd_verify_benchmark.restype = ct.c_bool
        self.reads.clear()  # Discard the fixture's MBR and P3 layout checks.
        self.sample.value = 1024
        self.assertFalse(self.lib.sd_verify_benchmark())  # too big for the compact P2
        self.assertFalse(self.reads)
        self.sample.value = 64
        self.assertTrue(self.lib.sd_verify_benchmark())
        self.assertIn("SHA-256 HW", self.console)
        self.assertIn("SD read through SHA-256 comparison", self.console)
        start = LAYOUT["ROOT_LBA"]
        blocks = (64 << 20) // 512
        self.assertEqual(self.reads[:64], [(start + i * 2048, 2048) for i in range(64)])
        streamed = self.reads[64:]
        self.assertEqual(streamed[0], (start, 7168))
        self.assertLessEqual(streamed[-1][1], 1024)
        self.assertEqual(sum(n for _, n in streamed), blocks)
        for lba, n in streamed:
            self.assertEqual(lba, start)
            self.assertTrue(0 < n <= 7168)
            start += n
        # Fail a streamed read while the previous hash is in flight. The
        # reference pass uses 1 MiB strides and won't hit this sector.
        self.read_fault = LAYOUT["ROOT_LBA"] + 7168
        self.assertFalse(self.lib.sd_verify_benchmark())
        self.assertTrue(self.lib.dmaIdle())
        self.assertIn("SD verification benchmark failed", self.console)
        self.assertFalse(self.writes)
        self.assertFalse(self.requests)

    def test_accelerator_uncached_buffer_bounds(self):
        self.lib.streamBuffer.restype = ct.c_void_p
        self.lib.readbackBuffer.restype = ct.c_void_p
        self.lib.stream_dma.argtypes = (ct.c_void_p, ct.c_uint32)
        self.lib.stream_dma.restype = ct.c_bool
        a, b = (self.lib.streamBuffer(i) for i in range(2))
        self.assertEqual(b - a, 4 << 20)
        for base in (a, b):
            self.assertTrue(self.lib.stream_dma(base, 3584 << 10))
            self.assertFalse(self.lib.stream_dma(base, 0))
            self.assertFalse(self.lib.stream_dma(base, (4 << 20) + 1))
            self.assertFalse(self.lib.stream_dma(base + 512, 512))
        for i in (0, 1):
            self.assertFalse(self.lib.stream_dma(self.lib.readbackBuffer(i), 512))

    def test_accelerator_64bit_selection(self):
        self.lib.accelerator_open.restype = ct.c_bool
        self.assertTrue(self.lib.accelerator_open())
        self.addCleanup(self.lib.accelerator_close)
        self.lib.readback_whole.argtypes = (ct.c_uint64,)
        self.lib.readback_whole.restype = ct.c_bool
        # Truncating the size at 32 bits would select a small single packet.
        self.assertTrue(self.lib.readback_whole(8192))
        self.assertFalse(self.lib.readback_whole((1 << 32) + 8192))
        self.assertTrue(self.lib.accelerate_readback((1 << 32) + 8192))
        self.assertTrue(self.lib.accelerate_readback(5376 << 20))
        self.lib.accelerator_close()
        # A failed self-test on reopen must invalidate an earlier success.
        self.sa.value = 10
        self.assertTrue(self.lib.accelerator_open())
        self.assertFalse(self.lib.accelerate_readback(5376 << 20))

    def test_accelerator_tx1_fragment_error_keeps_whole_files(self):
        self.sa.value = 2
        data = bytes(4 << 20)
        self.parts = (*self.parts[:-1], data)
        self.desc = deploy.manifest("test", {"tiboot3.bin": self.parts[0], "rootfs.ext4": data})
        self.assertTrue(self.network())
        self.assertIn("streaming self-test failed", self.console)
        self.assertIn("SHA-256 CPU", self.console)
        self.assertIn("SHA-256 HW", self.console)
        self.assertIn(", 1 SD files", self.console)

    def test_accelerator_stream_corruption_stops_install(self):
        data = bytes((4 << 20) + 513)
        self.parts = (*self.parts[:-1], data)
        self.desc = deploy.manifest("test", {"tiboot3.bin": self.parts[0], "rootfs.ext4": data})
        self.corrupt_lba = LAYOUT["ROOT_LBA"]
        self.assertFalse(self.network())
        self.assertIn("SHA-256 HW", self.console)
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertNotIn("Restarting complete", self.console)
        self.assertIsNone(self.cache())

    def test_accelerator_stream_rejection_restarts_full_file(self):
        # Pass the power-on checks, then reject the last packet of the
        # real readback with both descriptors returned and the rings idle.
        self.lib.accelerator_open.restype = ct.c_bool
        self.assertTrue(self.lib.accelerator_open())
        self.lib.accelerator_close()
        self.sa.value = 3
        data = hashlib.shake_256(b"retry").digest((4 << 20) + 1)
        self.parts = (*self.parts[:-1], data)
        self.desc = deploy.manifest("retry", {"tiboot3.bin": self.parts[0], "rootfs.ext4": data})
        self.assertTrue(self.network())
        self.assertIn("Restarting complete SD verification in software", self.console)
        self.assertIn("1 software fallbacks", self.console)
        # A short stream starts with a third of the file rounded down
        # to sectors; the software retry starts with a full 1 MiB.
        self.assertEqual([n for lba, n in self.reads if lba == LAYOUT["ROOT_LBA"]],
                         [len(data) // (3 * 512), 2048])
        self.assertEqual(self.cache(), self.desc)

    def test_accelerator_whole_file_corruption(self):
        self.corrupt_lba = LAYOUT["RAW_LBA"]
        self.assertFalse(self.network())
        self.assertIn("SHA-256 HW", self.console)
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertNotIn("Restarting complete", self.console)
        self.assertIsNone(self.cache())

    @unittest.skipUnless((ROOT / "build/debian-linux/deploy/rootfs.ext4").is_file(),
                         "prepare the Debian netboot bundle first")
    def test_accelerator_debian_readback_above_4gib(self):
        folder = ROOT / "build/debian-linux/deploy"
        info = (folder / "build-info.txt").read_text()
        digest = bytes.fromhex(re.search(r"(?m)^([a-f0-9]{64})  rootfs\.ext4$", info)[1])
        self.lib.verify_root.argtypes = (ct.c_uint64, ct.c_char_p)
        self.lib.verify_root.restype = ct.c_bool
        self.lib.accelerator_open.restype = ct.c_bool
        self.assertTrue(self.lib.accelerator_open())
        self.addCleanup(self.lib.accelerator_close)
        with (folder / "rootfs.ext4").open("rb", buffering=0) as root:
            size = root.seek(0, 2)
            self.assertGreater(size, 1 << 32)
            root.seek(0)

            def read_only(write, lba, ptr, blocks):
                n = blocks * 512
                if write or (lba - LAYOUT["ROOT_LBA"]) * 512 != root.tell() or n > 3584 << 10:
                    return False
                return root.readinto((ct.c_ubyte * n).from_address(ptr)) == n

            self.io = type(self.io)(read_only)
            ct.c_void_p.in_dll(self.lib, "io").value = ct.cast(self.io, ct.c_void_p).value
            self.assertTrue(self.lib.verify_root(size, digest))
            self.assertEqual(root.tell(), size)
            self.assertIn("SHA-256 HW", self.console)
            self.assertNotIn("SHA-256 CPU", self.console)

    def test_accelerator_second_sd_read_failure(self):
        data = bytes((1 << 20) + 513)
        self.parts = (*self.parts[:-1], data)
        self.desc = deploy.manifest("ddr", {"tiboot3.bin": self.parts[0], "rootfs.ext4": data})
        self.read_fault = LAYOUT["ROOT_LBA"] + 2048
        self.assertFalse(self.network())
        self.assertIn((self.read_fault, 2), self.reads)
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertNotIn("Restarting complete", self.console)
        self.assertIsNone(self.cache())

    def test_accelerator_whole_file_rejection(self):
        self.sa.value = 8
        self.assertTrue(self.network())
        self.assertIn("Restarting complete SD verification in software", self.console)
        self.assertIn("1 software fallbacks", self.console)
        self.assertEqual(sum(lba == LAYOUT["RAW_LBA"] for lba, _ in self.reads), 2)
        self.assertEqual(self.cache(), self.desc)

    def test_accelerator_whole_file_timeout(self):
        self.sa.value = 9
        self.assertFalse(self.network())
        self.assertNotIn("Restarting complete", self.console)
        self.assertIsNone(self.cache())

    def test_accelerator_ddr_self_test_fails(self):
        self.sa.value = 10
        self.assertTrue(self.network())
        self.assertIn("DDR readback self-test failed", self.console)
        self.assertIn("SHA-256 CPU", self.console)
        self.assertIn("SA3UL: 5 windows, 0 SD files", self.console)

    def test_pipeline_drains_and_retries_failed_proof(self):
        damaged = {65536}
        def corrupt(op, address, packet):
            if address in damaged:
                damaged.remove(address)
                return packet[:-1] + bytes([packet[-1] ^ 1])
            return packet
        self.mutate = corrupt
        self.assertTrue(self.network())
        self.assertIn("digest mismatches 1", self.console)
        self.assertEqual(self.cache(), self.desc)
        self.assertEqual(sum(lba == LAYOUT["RAW_LBA"] for lba, _ in self.writes), 1)

    def test_pipeline_corruption_never_reaches_card(self):
        self.mutate = lambda op, pos, p: p[:-1] + bytes([p[-1] ^ 1]) if pos == 65536 else p
        self.assertFalse(self.network())
        self.assertEqual(self.writes, [(128, 1), (256, 1), (LAYOUT["RAW_LBA"], 128)])
        self.assertIsNone(self.cache())
        self.assertTrue(self.lib.restore_local())

    def test_pipeline_stops_on_write_error(self):
        self.write_kib.value = 64
        self.limit = 3
        self.assertFalse(self.network())
        self.assertIsNone(self.cache())
        self.assertEqual(len(self.writes), 3)
        self.limit = None
        self.assertTrue(self.network())
        self.assertEqual(self.cache(), self.desc)

    def test_pipeline_software_and_readback_failure(self):
        ct.c_uint.in_dll(self.lib, "simulation").value = 0
        self.corrupt_lba = LAYOUT["RAW_LBA"]
        self.assertFalse(self.network())
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertIsNone(self.cache())

    def test_pipeline_rejects_oversize_and_unpaired(self):
        self.invalid_flags = 128 << 8
        self.assertFalse(self.network())
        self.invalid_flags = None
        self.bad_tag = True
        self.assertFalse(self.network())
        self.assertEqual(self.writes, [])


class DeploymentTests(DeploymentHarness):
    def test_custom_ext4_bounds_before_mbr_commit(self):
        self.custom_target()
        spec, _ = partitions.parse({"partitions": [
            {"number": 1, "filesystem": "fat32", "size_mib": 96},
            {"number": 2, "filesystem": "ext4", "size_mib": "remaining"},
        ]})
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)/"root.ext4"
            subprocess.run(["mkfs.ext4","-q","-F","-b","4096",root,"4096"],check=True)
            self.parts = (*self.parts[:4], root.read_bytes(), b"")
        self.desc = deploy.project_manifest("scope",self.parts,spec)
        good = self.desc,self.parts
        # Model an authenticated but faulty sender declaring a filesystem
        # larger than the transferred seed. Readback alone cannot detect it.
        bad = bytearray(self.parts[4])
        struct.pack_into("<I",bad,1028,4097)
        body = bytearray(self.desc[:-32])
        body[216:248] = hashlib.sha256(bad).digest()
        self.parts = (*self.parts[:4],bytes(bad),b"")
        self.desc = bytes(body)+hashlib.sha256(body).digest()
        before = self.card[:512]
        self.assertFalse(self.network())
        self.assertIn("filesystem geometry mismatch",self.console)
        self.assertEqual(self.card[:512],before)
        self.assertIsNone(self.cache())
        self.desc,self.parts = good
        self.assertTrue(self.network(),self.console)
        self.assertEqual(self.cache(),self.desc)
        self.assertEqual(struct.unpack_from("<II",self.card,470),(136*2048,224*2048))
        self.assertEqual(self.card[136<<20:152<<20],self.parts[4])

    def test_custom_preserve_survives_recovery_and_pending_retry(self):
        self.custom_target()
        self.assertTrue(self.network())
        table = self.card[:512]
        self.card[136<<20] = 88
        self.custom_target(boot=b"new", data=b"E")
        self.fail_write_lba = LAYOUT["PROJECT_LBA"]
        self.assertFalse(self.network())
        self.fail_write_lba = None
        self.assertIsNone(self.cache())
        self.assertTrue(self.lib.restore_local())
        self.assertEqual(self.card[:512], table)
        self.assertTrue(self.lib.layout_ok(len(self.card)//512))
        self.requests.clear()
        self.assertTrue(self.network(),self.console)
        self.assertNotIn(5,{op for op,_,_ in self.requests})
        self.assertEqual(self.card[136<<20],88)
        self.assertTrue(self.lib.restore_local())
        self.custom_target(name="other",data=b"Y")
        self.assertTrue(self.network())
        self.assertEqual(self.card[136<<20],ord("Y"))
        self.custom_target(name="other",data=b"N",keep=False)
        self.assertTrue(self.network())
        self.assertEqual(self.card[136<<20],ord("N"))

    def test_project_layout_preservation_and_legacy_transition(self):
        protected = self.card[LAYOUT["FAT_LBA"]*512:LAYOUT["PROJECT_LBA"]*512]
        mbr = self.card[:512]
        self.custom_target()
        self.assertTrue(self.network(),self.console)
        self.assertEqual(self.cache(),self.desc)
        self.assertEqual(self.card[:446],mbr[:446])
        self.assertEqual(self.card[478:494],mbr[478:494])
        self.assertEqual(self.card[510:512],mbr[510:])
        self.assertEqual(self.card[LAYOUT["FAT_LBA"]*512:LAYOUT["PROJECT_LBA"]*512],protected)
        self.assertEqual(self.writes[-3:],[(0,1),(128,1),(256,1)])
        self.assertIn(deploy.P4_OP,{op for op,_,_ in self.requests})
        self.assertTrue(self.lib.layout_ok(len(self.card)//512))
        self.assertFalse(self.lib.card_write_allowed(0,1))
        self.assertFalse(self.lib.card_write_allowed(136*2048-1,2))
        self.assertFalse(self.lib.card_write_allowed(144*2048-1,2))
        self.assertEqual(flash.NetbootLayout.load().installed_project(self.card,len(self.card)),"scope")
        self.card[136<<20] = 88
        self.custom_target(boot=b"new app", data=b"E")
        self.requests.clear()
        self.assertTrue(self.network(),self.console)
        self.assertNotIn(5,{op for op,_,_ in self.requests})
        self.assertEqual(self.card[136<<20],88)
        self.custom_target(name="other", data=b"K")
        self.assertTrue(self.network())
        self.assertEqual(self.card[136<<20],ord("K"))
        self.custom_target(name="other",boot_mib=112,data=b"S")
        self.assertTrue(self.network())
        self.assertEqual(self.card[152<<20],ord("S"))
        self.force = True
        self.card[152<<20] = 77
        self.assertTrue(self.network())
        self.assertEqual(self.card[152<<20],ord("S"))
        self.force = False
        self.desc,self.parts = self.linux_target()
        self.assertTrue(self.network(),self.console)
        self.assertTrue(self.lib.layout_ok(len(self.card)//512))
        self.assertEqual(self.card[104<<20],ord("R"))
        self.assertEqual(self.card[494:510],bytes(16))

    def test_custom_layout_invalid_before_write(self):
        self.custom_target()
        for offset, value in [(288, 0xffffffff), (292, 0x83), (293, 1), (294, 1),
                              (296, 0), (300, 0x05), (301, 2), (304, 900000), (308, 0)]:
            with self.subTest(offset=offset):
                body = bytearray(self.desc[:-32])
                struct.pack_into("<I" if offset % 8 == 0 else "<B",body,offset,value)
                bad = bytes(body)+hashlib.sha256(body).digest()
                self.assertFalse(self.lib.manifest_valid(bad))
        self.assertEqual(self.writes,[])

    def test_interrupted_table_publish_never_boots_mixed_project(self):
        self.custom_target()
        before = self.card[:512]
        self.fail_write_lba = 0
        self.assertFalse(self.network())
        self.assertEqual(self.card[:512],before)
        self.assertTrue(self.lib.layout_ok(len(self.card)//512))
        self.assertIsNone(self.cache())
        self.fail_write_lba = None
        self.assertTrue(self.network(),self.console)
        self.assertEqual(self.cache(),self.desc)

    def test_v2_card_and_recovery_with_damaged_project_partitions(self):
        self.assertEqual(len(self.card), 360 << 20)
        self.assertEqual(struct.unpack_from("<I", self.card, 440)[0], 0xbee16704)
        entries = [struct.unpack_from("<B3xB3xII", self.card, 446 + 16 * i) for i in range(4)]
        self.assertEqual(entries, [(0, 0x0c, 81920, 131072), (0, 0x83, 212992, 524288),
                                   (0x80, 0x0e, 16384, 65536), (0, 0, 0, 0)])
        p1, p2, p3 = (entry[2] * 512 for entry in entries[:3])
        self.assertEqual(self.card[p1 + 82:p1 + 90], b"FAT32   ")
        self.assertEqual(struct.unpack_from("<II", self.card, p1 + 28), (81920, 131072))
        self.assertEqual(self.card[p2 + 1080:p2 + 1082], b"\x53\xef")
        self.assertEqual(struct.unpack_from("<II", self.card, p3 + 28), (16384, 65536))
        self.assertEqual(subprocess.check_output([MCOPY, "-i", f"{IMAGE}@@{p3}", "::tiboot3.bin", "-"]),
                         (BUILD / "sd/stage/boot/tiboot3.bin").read_bytes())
        self.card[p1:p1 + 16384] = bytes(16384)  # primary and backup FAT32 boot records
        self.card[p2:p2 + 4096] = bytes(4096)
        self.assertTrue(self.lib.layout_ok(len(self.card) // 512))
        self.assertTrue(self.lib.restore_local())
        self.assertEqual(self.cache(), deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])[0])
        for position in (440, 446, 478, 494, p3 + 28, p3 + 43, p3 + 510):
            self.card[position] ^= 0x80
            self.assertFalse(self.lib.layout_ok(len(self.card) // 512), position)
            self.card[position] ^= 0x80

    def test_card_driver_write_boundaries(self):
        allowed = self.lib.card_write_allowed
        for start, count in [(0, 1), (128, 2), (256, 0), (8191, 2), (10239, 2), (10240, 1),
                             (16383, 2), (16384, 1), (16384, 65536), (81919, 1), (81919, 2),
                             (212991, 2), (737279, 2), (737280, 1), (212992, 0xffffffff), (0xffffffff, 2)]:
            self.assertFalse(allowed(start, count), (start, count))
        for start, count in [(128, 1), (256, 1), (1024, 4096), (5120, 3072), (8192, 2048),
                             (81920, 131072), (212992, 524288)]:
            self.assertTrue(allowed(start, count), (start, count))

    def test_scratch_test_is_scoped_verified_and_repeatable(self):
        first, end = LAYOUT["SCRATCH_LBA"], LAYOUT["FAT_LBA"]
        before = self.cache()
        self.assertFalse(self.lib.card_write_allowed(first, 256))
        write_ms = ct.c_uint32.in_dll(self.lib, "write_ms")
        write_ms.value = 2
        self.addCleanup(setattr, write_ms, "value", 0)
        expected = [(lba, 256) for lba in range(first, end, 256)] * 16
        self.assertEqual(len(expected), 128)
        for _ in range(2):
            self.writes.clear()
            self.assertTrue(self.lib.sd_write_benchmark())
            self.assertEqual(self.writes, expected)
            self.assertFalse(self.lib.card_write_allowed(first, 256))
            self.assertEqual(self.cache(), before)
        self.assertIn("62.50 MiB/s", self.console)
        self.assertIn("final readback passed", self.console)

        self.uart.clear()
        self.writes.clear()
        self.limit = 3
        self.assertFalse(self.lib.sd_write_benchmark())
        self.assertFalse(self.lib.card_write_allowed(first, 256))
        self.assertTrue(self.lib.card_write_allowed(LAYOUT["META0"], 1))
        self.assertEqual(self.writes, expected[:3])
        self.limit = None
        self.corrupt_lba = end - 256
        self.assertFalse(self.lib.sd_write_benchmark())
        self.assertNotIn("readback passed", self.console)
        self.writes.clear()
        self.assertFalse(self.lib.sd_write_benchmark())
        self.assertIn("unrecognized SD scratch data", self.console)
        self.assertEqual(self.writes, [])
        self.assertFalse(self.lib.layout_ok(0))
        self.assertFalse(self.lib.sd_write_benchmark())
        self.assertEqual(self.writes, [])

    def test_flash_to_full_card_and_deploy(self):
        # Reproduce the 31.91 GB card that fell back to raw boot with P3 at
        # the far end. Nothing beyond the 360 MiB template should be written.
        blocks = 62333952
        size = blocks * 512
        p3 = LAYOUT["FAT_LBA"]
        tail = (blocks - 65536) * 512
        with IMAGE.open("rb") as source, tempfile.NamedTemporaryFile() as target:
            target.truncate(size)
            target.seek(tail)
            target.write(b"skipped")
            with redirect_stdout(io.StringIO()):
                flash.write_netboot(source, target, size)
            target.flush()
            self.assertEqual(Path(target.name).stat().st_size, size)
            self.assertEqual(subprocess.check_output([MCOPY, "-i", f"{target.name}@@{p3 * 512}",
                                                      "::tiboot3.bin", "-"]),
                             (BUILD / "sd/stage/boot/tiboot3.bin").read_bytes())
            template = self.card
            self.card = mmap.mmap(target.fileno(), 0, access=mmap.ACCESS_WRITE)
            self.addCleanup(self.card.close)
            # Only the end CHS and sector count of MBR entry 2 may differ.
            self.assertEqual(self.card[:467], template[:467])
            self.assertEqual(self.card[470:474], template[470:474])
            self.assertEqual(hashlib.sha256(memoryview(self.card)[478:len(template)]).digest(),
                             hashlib.sha256(memoryview(template)[478:]).digest())
            self.assertEqual(self.card[tail:tail + 7], b"skipped")
            self.assertEqual(struct.unpack_from("<II", self.card, 470), (212992, 62120960))
            self.assertEqual(struct.unpack_from("<II", self.card, 486), (16384, 65536))
            self.assertTrue(self.lib.layout_ok(blocks))
            self.assertFalse(self.lib.card_write_allowed(p3, 1))
            self.assertTrue(self.lib.card_write_allowed(blocks - 1, 1))
            self.assertFalse(self.lib.card_write_allowed(blocks - 1, 2))
            self.assertFalse(self.lib.card_write_allowed(blocks, 1))
            self.assertFalse(self.lib.card_write_allowed(blocks - 1, 0xffffffff))
            # The root can cross 4 GiB and fill P2, never the sector after it.
            desc = self.cache()
            capacity = (blocks - LAYOUT["ROOT_LBA"]) * 512
            for length, valid in [((1 << 32) + 512, True), (capacity, True), (capacity + 1, False)]:
                body = bytearray(desc[:-32])
                struct.pack_into("<Q", body, 48 + 4 * 40, length)
                self.assertEqual(self.lib.manifest_valid(bytes(body) + hashlib.sha256(body).digest()), valid)
            updater = slice(p3 * 512, LAYOUT["PROJECT_LBA"] * 512)
            protected = self.card[updater]
            _, original = deploy.snapshot("netboot", self.options["netboot"][1])
            seed = b"rootfs" * 2000
            self.desc = deploy.manifest("linux", {"tiboot3.bin": original[0], "rootfs.ext4": seed})
            self.parts = (*original[:-1], seed)
            self.assertTrue(self.network())
            root = LAYOUT["ROOT_LBA"] * 512
            self.assertEqual(self.card[root:root + len(seed)], seed)
            self.card[root] ^= 1  # Linux has grown its filesystem since installation
            self.card[size - 1] = 123
            self.writes.clear()
            self.assertTrue(self.network())
            self.assertEqual(self.writes, [])
            self.assertEqual(self.card[size - 1], 123)
            self.assertTrue(self.lib.restore_local())
            self.assertEqual(self.card[updater], protected)

            # Failure must invalidate any previously accepted write boundary.
            for pos in (454, 458, 470, 474, 486, 490, p3 * 512 + 28):
                self.card[pos] ^= 1
                self.assertFalse(self.lib.layout_ok(blocks))
                self.assertFalse(self.lib.card_write_allowed(8192, 1))
                self.card[pos] ^= 1
                self.assertTrue(self.lib.layout_ok(blocks))
            self.assertFalse(self.lib.layout_ok(blocks - 1))

    def test_flash_rejects_invalid_capacity_and_old_templates_before_writing(self):
        target = io.BytesIO()
        with IMAGE.open("rb") as source:
            for size in (len(self.card) - 512, len(self.card) + 1, 1 << 41):
                with self.assertRaises(RuntimeError):
                    flash.write_netboot(source, target, size)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "sd.img"
            (path.parent / "build-info.txt").write_text(deploy.LAYOUT_TAG + "\nNetboot sizing: P3 at card end\n")
            with path.open("w+b") as source:
                source.truncate(len(self.card))
                with self.assertRaises(RuntimeError):
                    flash.write_netboot(source, target, 32 << 30)
        self.assertEqual(target.getvalue(), b"")

    @unittest.skipUnless((ROOT / "build/debian-linux/deploy/rootfs.ext4").is_file(),
                         "prepare the Debian netboot bundle first")
    def test_debian_manifest_and_final_chunk_against_firmware(self):
        self.desc, self.parts = deploy.read_bundle("debian-linux", ROOT / "build/debian-linux/deploy")
        root = self.parts[4]
        self.assertIsInstance(root, memoryview)
        self.assertGreater(len(root), 1 << 32)
        # The same artifact must be rejected before any writes on a small card.
        self.assertFalse(self.network())
        self.assertEqual(self.writes, [])
        blocks = len(root) // 512
        if self.desc.startswith(b"BYAI-v06"):
            blocks += struct.unpack_from("<I",self.desc,288)[0] - (LAYOUT["ROOT_LBA"]-LAYOUT["PROJECT_LBA"])
        # P2 itself can start beyond the end of the 360 MiB provisioning
        # template. Give the bounds-checking driver the actual virtual card.
        expanded = mmap.mmap(-1, (LAYOUT["ROOT_LBA"]+blocks)*512)
        self.addCleanup(expanded.close)
        expanded[:LAYOUT["PROJECT_LBA"]*512] = self.card[:LAYOUT["PROJECT_LBA"]*512]
        self.card = expanded
        struct.pack_into("<I", self.card, 474, blocks)
        self.assertTrue(self.lib.layout_ok(LAYOUT["ROOT_LBA"] + blocks))
        self.assertTrue(self.lib.manifest_valid(self.desc))
        # Stop the mock installation after the first window, before SD writes.
        self.limit = 2  # PENDING journal copies
        self.assertFalse(self.network())
        self.assertIn("SD write failed", self.console)
        self.assertEqual(self.writes, [(128, 1), (256, 1)])
        chunk = self.window * self.payload
        offset = (len(root) - 1) // chunk * chunk
        count = len(root) - offset
        self.frames.clear()
        self.drop_positions = {offset}
        self.assertTrue(self.lib.fetch_tail(offset, count))
        self.assertIsNone(self.error)
        self.assertFalse(self.drop_positions)
        self.assertIn((5, offset, 1), self.requests)
        self.assertEqual(ct.string_at(self.lib.transfer_buffer(0), count), root[offset:])

    def test_linux_snapshot_enables_growth_without_modifying_the_bundle(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            shutil.copytree(self.options["netboot"][1], folder, dirs_exist_ok=True)
            boot = folder / "boot.img"
            boot.write_bytes(bytes(512))
            tools = Path(MCOPY).parent
            subprocess.run([tools / "mformat", "-i", boot, "-F", "-H", str(LAYOUT["PROJECT_LBA"]),
                            "-T", "131072", "::"], check=True)
            subprocess.run([tools / "mmd", "-i", boot, "::/extlinux"], check=True)
            config = (ROOT / "projects/base-linux/boot/extlinux/extlinux.conf").read_bytes()
            path = "::/extlinux/extlinux.conf"
            subprocess.run([MCOPY, "-i", boot, "-", path], input=config, check=True)
            seed = b"test seed" * 1024
            (folder / "rootfs.ext4").write_bytes(seed)
            source = boot.read_bytes()
            with (folder / "build-info.txt").open("a") as info:
                for name, data in (("boot.img", source), ("rootfs.ext4", seed)):
                    print(f"{hashlib.sha256(data).hexdigest()}  {name}", file=info)

            desc, parts = deploy.snapshot("linux", folder)
            self.assertEqual(deploy.snapshot("linux", folder), (desc, parts))
            self.assertEqual(boot.read_bytes(), source)
            self.assertEqual(parts[4], seed)
            sent = folder / "sent.img"
            sent.write_bytes(parts[3])
            args = subprocess.check_output([MCOPY, "-i", sent, path, "-"])
            self.assertIn(b"root=PARTUUID=bee16704-02", args)
            self.assertEqual(args.count(b"systemd.wants=systemd-growfs-root.service"), 1)
            self.assertIn(b"fatload mmc 1:1", subprocess.check_output([MCOPY, "-i", sent, "::uEnv.txt", "-"]))
            self.assertEqual(deploy.linux_boot_image(parts[3]), parts[3])
            self.desc, self.parts = desc, parts
            self.assertTrue(self.network())
            self.assertEqual(self.cache(), desc)
            start = LAYOUT["PROJECT_LBA"] * 512
            self.assertEqual(self.card[start:start + len(parts[3])], parts[3])
            boot.write_bytes(parts[3])
            with self.assertRaisesRegex(ValueError, "checksum"):
                deploy.snapshot("linux", folder)

    def test_reject_wrong_layout_or_oversize_before_any_writes(self):
        before = self.cache()
        desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.force = True
        # A valid digest must not allow writes outside the actual card.
        for offset, value in [(40, 0xbee16703), (48 + 3 * 40, (64 << 20) + 1),
                              (48 + 4 * 40, (256 << 20) + 1), (48 + 4 * 40, (1 << 32) + 512),
                              (48 + 4 * 40, (1 << 64) - 1)]:
            body = bytearray(desc[:-32])
            struct.pack_into("<Q", body, offset, value)
            self.desc = bytes(body) + hashlib.sha256(body).digest()
            self.requests.clear()
            self.assertFalse(self.network())
            self.assertEqual([op for op, _, _ in self.requests], [0, deploy.FAILED])
            self.assertEqual(self.writes, [])
            self.assertEqual(self.cache(), before)

    def test_host_does_not_relabel_old_bundles(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "projects/demo").mkdir(parents=True)
            folder = root / "build/demo/deploy"
            shutil.copytree(self.options["netboot"][1], folder)
            self.assertIn("demo", deploy.bundles(root))
            info = folder / "build-info.txt"
            current = info.read_text()
            for tag in ("", "Netboot layout: 0xbee16703"):
                info.write_text(current.replace(deploy.LAYOUT_TAG, tag))
                self.assertNotIn("demo", deploy.bundles(root))
                with self.assertRaisesRegex(ValueError, "layout"):
                    deploy.snapshot("demo", folder)

    def test_installer_and_network(self):
        self.desc, self.parts = deploy.snapshot("netboot", self.options["netboot"][1])
        self.assertEqual(self.cache(), self.desc)
        self.assertTrue(self.lib.restore_local())
        self.assertEqual(self.cache(), deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])[0])
        self.assertNotIn("Downloaded:", self.console)
        self.uart.clear()
        self.drop = True
        self.assertTrue(self.network())
        self.assertIn((1, 0, 2), self.requests)
        # A retried packet and the partial final sector count only once.
        self.assertIn(f"Downloaded:    {len(self.parts[0]) / 1024:.1f} KiB", self.console)
        self.assertEqual(self.console.count("[####################] 100%"), 2)
        self.assertEqual(self.requests[-1][0], deploy.DONE)
        self.assertEqual(self.cache(), self.desc)
        self.assertTrue(all(l in (LAYOUT["META0"], LAYOUT["META1"]) or
                            LAYOUT["RAW_LBA"] <= l < l + n <= LAYOUT["LOCAL_LBA"] for l, n in self.writes))
        self.writes.clear()
        self.uart.clear()
        self.assertTrue(self.network())
        self.assertEqual(self.writes, [])
        self.assertIn("Cached build matches", self.console)
        self.assertNotIn("100%", self.console)
        self.assertNotIn("Transfer complete", self.console)
        self.force = True
        self.assertTrue(self.network())
        self.assertTrue(self.writes)
        self.assertEqual(self.console.count("Transfer complete"), 1)

    def test_small_window_and_single_use_handoff(self):
        self.window = 8
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertTrue(self.network())
        self.assertEqual(set(self.versions), {b"BYQ4"})
        self.assertIn("8 x 1024", self.console)
        self.assertTrue(all(n <= 16 for _, n in self.writes))
        self.reads.clear()
        result = ct.create_string_buffer(deploy.MANIFEST_SIZE)
        self.assertTrue(self.lib.boot_verified(result))
        self.assertEqual(result.raw, self.desc)
        self.assertEqual(self.reads, [(128, 1), (256, 1)])
        self.assertFalse(self.lib.boot_verified(result))
        self.card[8192 * 512 + 50] ^= 1
        self.assertIsNone(self.cache())

    def test_window_negotiation_selective_loss_and_buffer_reuse(self):
        self.polls.value = 256  # enough DMA time to receive and hash an entire following buffer
        self.force = True
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        for self.window, self.payload in [(8, 1024), (16, 1280), (32, 1024), (64, 1280),
                                         (64, 1344), (128, 1024)]:
            with self.subTest(packets=self.window, payload=self.payload):
                self.peak = 0
                self.requests.clear()
                self.uart.clear()
                self.duplicate = True
                self.drop_positions = {i * self.payload for i in (1, 31, 33, 65, 127) if i < self.window}
                self.assertTrue(self.network())
                self.assertFalse(self.drop_positions)
                self.assertIn(f"{self.window} x {self.payload}", self.console)
                self.assertIn("duplicates 1", self.console)
                self.assertLessEqual(self.peak, 25)
                if self.window >= 32:
                    self.assertEqual(self.requests[1], (1, 0, (1 << 24) - 1))
                if self.window == 128:
                    self.assertIn((1, 0, (1 << 31) | 2), self.requests)
                    self.assertIn((1, 96 * self.payload, 1 << 31), self.requests)
                self.assertEqual(self.cache(), self.desc)
                raw = LAYOUT["RAW_LBA"] * 512
                self.assertEqual(self.card[raw:raw + len(self.parts[0])], self.parts[0])

    def test_malformed_negotiation_and_authenticated_partial_replies(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        for flags in (12 << 8, 129 << 8, 128 << 8 | 2, 128 << 8 | 8, 64 << 8 | 10,
                      16 << 8 | deploy.BENCHMARK, 0xffffffff, 0, 1):
            self.invalid_flags = flags
            self.assertFalse(self.network())
            self.assertEqual(self.writes, [])
        self.invalid_flags = None
        self.malformed = True
        self.polls.value = 0  # PIO: no background work
        self.assertTrue(self.network())
        self.assertEqual(set(self.versions), {b"BYQ4"})
        self.assertIn((1, 0, 1), self.requests)
        self.assertIn("rejected 1", self.console)
        self.assertEqual(self.cache(), self.desc)

    def test_selectively_retries_missing_and_forged_proofs(self):
        self.window = 16
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.drop_positions = {0}
        bad = {16384, 32768, 49152}

        def corrupt_proof(op, pos, data):
            if pos not in bad:
                return data
            bad.remove(pos)
            if pos == 16384:  # wrong digest with original tag
                i = deploy.HEADER.size
                return data[:i] + bytes([data[i] ^ 1]) + data[i + 1:]
            if pos == 32768:  # omit mandatory proof entirely
                return data[:deploy.HEADER.size - 4] + bytes(4) + data[deploy.HEADER.size + 64:]
            return data[:deploy.HEADER.size - 4] + struct.pack("<I", 1) + data[deploy.HEADER.size:]

        self.mutate = corrupt_proof
        self.assertTrue(self.network())
        self.assertEqual(set(self.versions), {b"BYQ4"})
        self.assertFalse(bad)
        for pos in (0, 16384, 32768, 49152):
            self.assertIn((1, pos, 1), self.requests)
        self.assertIn("digest mismatches 0", self.console)
        self.assertEqual(self.cache(), self.desc)

    def test_proof_cannot_be_moved_between_identical_chunks(self):
        # Two identical chunks have the same hash. Reusing the first proof
        # with the second packet's header must still fail authentication.
        _, firmware = deploy.snapshot("netboot", self.options["netboot"][1])
        self.window = 16
        chunk = self.window << 10
        fat = b"F" * (2 * chunk)
        self.desc = deploy.manifest("example", {"tiboot3.bin": firmware[0], "boot.img": fat})
        self.parts = (firmware[0], b"", b"", fat, b"")
        self.polls.value = 64
        proof = None

        def replay(op, pos, data):
            nonlocal proof
            i = deploy.HEADER.size
            if pos == 0:
                proof = data[i:i + 64]
            if pos == chunk:
                return data[:i] + proof + data[i + 64:]
            return data

        self.mutate = replay
        self.assertFalse(self.network())
        self.assertEqual(self.requests.count((4, chunk, 1)), 4)
        self.assertEqual(self.writes, [(128, 1), (256, 1), (LAYOUT["PROJECT_LBA"], 32)])
        self.assertIsNone(self.cache())

    def test_corrupt_payload_restarts_only_the_affected_chunk(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.polls.value = 64
        self.payload = 1280
        self.window = 8
        chunk = self.window * self.payload
        damaged = {0, chunk + 3 * self.payload, (len(self.parts[0]) - 1) // self.payload * self.payload}

        def corrupt_once(op, pos, data):
            if pos in damaged:
                damaged.remove(pos)
                return data[:-1] + bytes([data[-1] ^ 1])
            return data

        self.mutate = corrupt_once
        self.assertTrue(self.network())
        self.assertFalse(damaged)
        self.assertIn("digest mismatches 3", self.console)
        self.assertEqual(self.requests.count((1, chunk, 255)), 2)
        self.assertEqual(self.requests.count((1, 2 * chunk, 255)), 1)
        self.assertEqual(len(self.writes), 4 + (len(self.parts[0]) + chunk - 1) // chunk)
        self.assertEqual(self.cache(), self.desc)

    def test_prefetched_corrupt_chunk_never_reaches_sd(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.polls.value = 256
        second = 128 << 10
        raw = LAYOUT["RAW_LBA"]
        before = self.card[raw * 512 + second:raw * 512 + 2 * second]

        def corrupt_always(op, pos, data):
            return data[:-1] + bytes([data[-1] ^ 1]) if pos == second + 1024 else data

        self.mutate = corrupt_always
        self.assertFalse(self.network())
        self.assertEqual(self.writes, [(128, 1), (256, 1), (raw, 256)])
        self.assertEqual(self.card[raw * 512 + second:raw * 512 + 2 * second], before)
        self.assertIn("digest mismatches 2", self.console)
        self.assertEqual(self.requests[-1][0], deploy.FAILED)
        self.assertIsNone(self.cache())
        self.assertTrue(self.lib.restore_local())
        self.assertEqual(self.cache(), self.desc)

    def test_benchmark_rejects_bad_payload_without_writes(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.mutate = lambda op, pos, data: data[:-1] + bytes([data[-1] ^ 1])
        self.assertFalse(self.lib.network_benchmark())
        self.assertIsNone(self.error)
        self.assertEqual(self.requests[-1][0], deploy.FAILED)
        self.assertIn("digest mismatches 2", self.console)
        self.assertEqual(self.writes, [])

    def test_rx_profiling_wrap_and_plain_comparison(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.payload = 1344
        ticks = ct.c_uint32.in_dll(self.lib, "ticks")
        ticks.value = 0xfffff000
        self.drop_positions = {1344}
        self.assertTrue(self.lib.network_benchmark())
        self.assertIsNone(self.error)
        self.assertIn("64 x 1344", self.console)
        self.assertRegex(self.console, r"empty polls [1-9]\d*")
        self.assertIn("TX DMA wait", self.console)
        self.assertIn("RX wall", self.console)
        self.assertIn("remaining (control and profiling)", self.console)
        self.assertTrue(self.console.endswith("-COMPLETE\r\n\r\n"))
        self.assertLess(ticks.value, 100000000)
        self.uart.clear()
        before = ticks.value
        self.assertTrue(self.lib.network_benchmark_plain())
        self.assertIsNone(self.error)
        self.assertEqual(before, ticks.value)
        self.assertIn("Cycle profiling off", self.console)
        self.assertNotIn("empty polls", self.console)
        self.assertIn("Authenticated RX", self.console)
        self.assertEqual(self.writes, [])

    def test_sd_write_report_counts_padded_data_and_excludes_journal(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.polls.value = 0
        write_ms = ct.c_uint32.in_dll(self.lib, "write_ms")
        write_ms.value = 12
        self.addCleanup(setattr, write_ms, "value", 0)
        self.assertTrue(self.network())
        payload = [(lba, n) for lba, n in self.writes if lba >= LAYOUT["RAW_LBA"]]
        size = sum(n * 512 for _, n in payload)
        self.assertIn(f"SD write tiboot3.bin: {size} bytes in {len(payload) * 12000} us", self.console)
        self.assertIn(f"{len(payload)} calls, max 12000 us, {len(payload)} >=10 ms", self.console)
        self.assertEqual(self.console.count("SD write "), 1)

    def test_pipelined_install_and_readback_all_slots(self):
        self.polls.value = 64
        self.probe_arp = True
        self.payload = 1280
        _, recovery = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        data = {"tiboot3.bin": recovery[0]}
        for index, (filename, _, _) in enumerate(deploy.SLOTS[1:], 1):
            data[filename] = hashlib.shake_256(filename.encode()).digest((index << 18) + 513)
        self.desc = deploy.manifest("linux", data)
        self.parts = tuple(data[f] for f, _, _ in deploy.SLOTS)
        self.drop_positions = {64 * self.payload, 101 * self.payload}
        self.assertTrue(self.network())
        self.assertFalse(self.drop_positions)
        self.assertEqual(len(re.findall(r"\rSHA-256 CPU +\[#{20}\] 100%[^\r]* OK\r\n", self.console)), 5)
        self.assertEqual(self.arp_replies, 1)
        self.assertRegex(self.console, r"During SD I/O: [1-9]\d* packets received, [1-9]\d* KiB hashed")
        for filename, start, _ in deploy.SLOTS:
            offset = LAYOUT[start] * 512
            end = offset + len(data[filename])
            self.assertEqual(self.card[offset:end], data[filename])
            self.assertEqual(self.card[end:end + (-end % 512)], bytes(-end % 512))
        self.assertEqual(self.cache(), self.desc)
        self.writes.clear()
        self.reads.clear()
        self.assertTrue(self.network())
        self.assertFalse(self.writes)
        self.assertTrue(all(lba < LAYOUT["PROJECT_LBA"] for lba, _ in self.reads))

    def test_accelerator_windows_and_pipelined_readback(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.polls.value = 256
        self.payload = 1344
        self.drop_positions = {0, 1344}
        self.assertTrue(self.network())
        self.assertIn("SA3UL windows, software SD verification", self.console)
        self.assertIn("SA3UL: 4 windows, 0 SD files", self.console)
        self.assertEqual(self.cache(), self.desc)
        self.lib.accelerator_validate(False)
        self.assertIn("SD streaming enabled below 4 GiB", self.console)
        self.force = True
        self.uart.clear()
        self.assertTrue(self.network())
        self.assertIn("SA3UL: 4 windows, 1 SD files", self.console)
        self.assertIn("\rSHA-256 HW ", self.console)
        self.assertGreater(ct.c_uint.in_dll(self.lib, "overlappedReads").value, 0)
        self.assertEqual(self.cache(), self.desc)
        self.lib.accelerator_toggle()
        self.uart.clear()
        self.assertTrue(self.network())
        self.assertIn("SA3UL: 0 windows, 0 SD files", self.console)

    def test_accelerator_rejected_fragments_keep_software_verification(self):
        self.sa.value = 2
        self.lib.accelerator_validate(False)
        self.assertIn("Hardware SD verification disabled", self.console)
        self.assertEqual(self.writes, [])
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertTrue(self.network())
        self.assertIn("SA3UL windows, software SD verification", self.console)
        self.assertEqual(self.cache(), self.desc)

    def test_accelerator_readback_failure_restarts_at_zero(self):
        self.lib.accelerator_validate(False)
        self.sa.value = 3
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertTrue(self.network())
        self.assertIn("Restarting complete SD verification in software", self.console)
        self.assertLess(self.console.index("\rSHA-256 HW "), self.console.index("\rSHA-256 CPU "))
        self.assertIn("1 software fallbacks", self.console)
        self.assertEqual(self.reads.count((LAYOUT["RAW_LBA"], 256)), 2)
        self.assertEqual(self.cache(), self.desc)

    def test_accelerator_bad_readback_digest_fails_closed(self):
        self.lib.accelerator_validate(False)
        self.sa.value = 4
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertFalse(self.network())
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertNotIn("Restarting complete", self.console)
        self.assertIsNone(self.cache())

    def test_accelerator_timeout_stops_install(self):
        self.sa.value = 5
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertFalse(self.network())
        self.assertEqual(self.writes, [(128, 1), (256, 1)])
        self.assertNotIn("verified and committed", self.console)

    def test_accelerator_rejection_rehashes_before_write(self):
        self.sa.value = 6
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.mutate = lambda op, pos, data: data[:-1] + bytes([data[-1] ^ 1])
        self.assertFalse(self.network())
        self.assertIn("digest mismatches 2", self.console)
        self.assertIn("1 software fallbacks", self.console)
        self.assertEqual(self.writes, [(128, 1), (256, 1)])

    def test_accelerator_failed_self_test_and_unsafe_tail(self):
        self.sa.value = 7
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertTrue(self.network())
        self.assertIn("window self-test failed", self.console)
        self.assertIn("SA3UL: 0 windows", self.console)
        self.sa.value = 1
        self.lib.accelerator_validate(False)
        self.assertTrue(self.lib.accelerator_open())
        self.assertFalse(self.lib.accelerate_readback((1 << 32) + 512))
        self.assertTrue(self.lib.accelerate_readback((1 << 20) + 241))
        self.assertTrue(self.lib.accelerate_readback((1 << 20) + 513))
        self.lib.accelerator_close()

    def test_accelerator_large_gate_checks_full_stream(self):
        self.lib.accelerator_validate(True)
        self.assertIn("SD streaming enabled including large files", self.console)
        self.assertEqual(self.writes, [])
        self.assertTrue(self.lib.accelerator_open())
        self.assertTrue(self.lib.accelerate_readback(5376 << 20))
        self.assertTrue(self.lib.accelerate_readback((1 << 32) + 255))
        self.lib.accelerator_close()

    def test_accelerator_sd_failure_drains_previous_hash(self):
        self.lib.accelerator_validate(False)
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.read_fault = LAYOUT["RAW_LBA"] + 256
        self.assertFalse(self.network())
        self.assertTrue(self.lib.dmaIdle())
        self.assertIsNone(self.cache())
        self.assertNotIn("Restarting complete", self.console)
        self.read_fault = None
        self.assertTrue(self.network())
        self.assertIn("SA3UL windows, software SD verification", self.console)
        self.assertEqual(self.cache(), self.desc)

    def test_accelerator_small_tail_and_wrong_manifest_digest(self):
        _, original = deploy.snapshot("netboot", self.options["netboot"][1])
        data = b"B" * ((128 << 10) + 245)
        self.parts = (*original[:-1], data)
        self.desc = deploy.manifest("demo", {"tiboot3.bin": original[0], "rootfs.ext4": data})
        self.lib.accelerator_validate(False)
        self.assertTrue(self.network())
        self.assertIn("SA3UL: 1 windows, 1 SD files", self.console)
        self.assertIn((LAYOUT["ROOT_LBA"], 255), self.reads)
        self.assertIn((LAYOUT["ROOT_LBA"] + 255, 2), self.reads)
        self.force = True
        self.parts = (*original[:-1], b"X" * len(data))
        self.assertFalse(self.network())
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertIsNone(self.cache())

    def linux_target(self):
        _, firmware = deploy.snapshot("netboot", self.options["netboot"][1])
        data = {"tiboot3.bin": firmware[0], "tispl.bin": b"S" * 3501, "u-boot.img": b"U" * 4567,
                "boot.img": b"F" * 17408, "rootfs.ext4": b"R" * 32768}
        return deploy.manifest("linux", data), tuple(data[name] for name, _, _ in deploy.SLOTS)

    def test_return_from_recovery_preserves_grown_root_and_rechecks_boot(self):
        self.desc, self.parts = self.linux_target()
        self.assertTrue(self.network())
        root = LAYOUT["ROOT_LBA"] * 512
        self.card[root + 1030] ^= 1  # runtime filesystem changes
        self.card[-1] = 42
        self.assertTrue(self.lib.restore_local())
        self.assertEqual(self.cache(), deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])[0])
        self.assertTrue(self.lib.layout_ok(len(self.card) // 512))
        self.requests.clear()
        self.writes.clear()
        self.reads.clear()
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 1, deploy.DONE})
        self.assertEqual(self.cache(), self.desc)
        self.assertTrue(all(lba < LAYOUT["ROOT_LBA"] for lba, _ in self.reads))
        self.assertTrue(all(lba < LAYOUT["LOCAL_LBA"] for lba, _ in self.writes))
        self.assertEqual(self.card[root + 1030], ord("R") ^ 1)
        self.assertEqual(self.card[-1], 42)

        self.assertTrue(self.lib.restore_local())
        self.card[LAYOUT["TISPL_LBA"] * 512] ^= 1
        self.card[LAYOUT["PROJECT_LBA"] * 512] ^= 1
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 1, 2, 4, deploy.DONE})
        self.assertEqual(self.card[LAYOUT["PROJECT_LBA"] * 512], ord("F"))
        self.assertEqual(self.cache(), self.desc)

    def test_slot_cache_tracks_overwrites_and_force(self):
        linux = self.linux_target()
        self.desc, self.parts = linux
        self.assertTrue(self.network())
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.assertTrue(self.network())
        # An RTOS bundle replaces P1 but leaves the Linux boot stages and P2.
        fat = b"rtos" * 3000
        self.desc = deploy.manifest("rtos", {"tiboot3.bin": self.parts[0], "boot.img": fat})
        self.parts = (self.parts[0], b"", b"", fat, b"")
        self.assertTrue(self.network())
        self.desc, self.parts = linux
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 1, 4, deploy.DONE})
        self.assertTrue(self.lib.restore_local())
        self.force = True
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, set(range(7)))

    def test_rtos_data_replaces_linux_seed_and_caches_independently(self):
        self.desc, self.parts = linux = self.linux_target()
        self.assertTrue(self.network())
        start = LAYOUT["ROOT_LBA"] * 512
        loader = self.parts[0]
        def project(boot, data):
            self.desc = deploy.manifest("camera", {"tiboot3.bin": loader, "boot.img": boot,
                                                    "data.img": data})
            self.parts = (loader, b"", b"", boot, data)
            self.requests.clear()
            self.assertTrue(self.network())
            return {op for op, _, _ in self.requests}

        data = b"M" * 32768
        self.assertEqual(project(b"A"*4096, data), {0, 4, 5, deploy.DONE})
        self.assertEqual(self.card[start:start+len(data)], data)
        self.assertEqual(project(b"B"*4096, data), {0, 4, deploy.DONE})
        self.assertEqual(project(b"B"*4096, b"N"*32768), {0, 5, deploy.DONE})
        self.assertTrue(self.lib.restore_local())
        self.desc, self.parts = linux
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertIn(5, {op for op, _, _ in self.requests})
        self.assertEqual(self.card[start:start+32768], self.parts[4])

    def test_interrupted_replacement_cannot_resurrect_old_seed(self):
        self.window = 16
        linux = self.linux_target()
        self.desc, self.parts = linux
        self.assertTrue(self.network())
        self.assertTrue(self.lib.restore_local())
        self.parts = (*self.parts[:-1], b"X" * 32768)
        self.desc = deploy.manifest("changed", dict(zip((s[0] for s in deploy.SLOTS), self.parts)))
        interrupted = self.desc, self.parts
        self.limit = len(self.writes) + 3  # both PENDING records and half of P2
        self.assertFalse(self.network())
        self.assertIsNone(self.cache())
        self.limit = None
        self.assertTrue(self.lib.restore_local())
        self.desc, self.parts = interrupted
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertIn(5, {op for op, _, _ in self.requests})
        root = LAYOUT["ROOT_LBA"] * 512
        self.assertEqual(self.card[root:root + 32768], self.parts[4])

    def test_sram_validation_detects_corruption_before_writes(self):
        bad = ct.c_uint.in_dll(self.lib, "bad_ram")
        bad.value = 1
        try:
            self.assertFalse(self.lib.test_transfer_buffers())
        finally:
            bad.value = 0
        self.assertEqual(self.writes, [])

    def test_default_window_after_recovery_and_repeated_sram_checks(self):
        self.desc, self.parts = deploy.snapshot("netboot", self.options["netboot"][1])
        self.assertTrue(self.lib.restore_local())
        self.assertTrue(self.lib.test_transfer_buffers())
        self.assertTrue(self.lib.test_transfer_buffers())
        self.writes.clear()
        self.reads.clear()
        self.assertTrue(self.network())
        self.assertIn("128 x 1024 bytes per window", self.console)
        self.assertIn((LAYOUT["RAW_LBA"], 256), self.writes)
        self.assertIn((LAYOUT["RAW_LBA"] + 256, 256), self.reads)
        self.assertEqual(self.cache(), self.desc)

    def test_benchmark_never_installs_and_limits_large_packets_to_buffer(self):
        self.force = True
        self.payload = 1280
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        before = self.cache()
        self.assertTrue(self.lib.network_benchmark())
        self.assertIsNone(self.error)
        self.assertEqual(self.requests[-1][0], deploy.BENCH_DONE)
        self.assertIn("64 x 1280", self.console)
        self.assertIn("Authenticated RX", self.console)
        self.assertNotIn("committed", self.console)
        self.assertEqual(self.writes, [])
        self.assertEqual(self.cache(), before)

    def test_exhausted_retries_and_sd_failures_leave_pending_recoverable(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.silence = True
        self.assertFalse(self.network())
        self.assertEqual(sum(op == 1 for op, _, _ in self.requests), 5)
        self.assertIsNone(self.cache())
        self.silence = False
        self.limit = len(self.writes) + 3  # interrupt with the next buffer prefetched
        self.assertFalse(self.network())
        self.assertIsNone(self.cache())
        self.limit = None
        self.read_fault = LAYOUT["RAW_LBA"] + 256  # second 128 KiB verification buffer
        self.assertFalse(self.network())
        self.assertIsNone(self.cache())
        self.assertNotIn("Transfer complete", self.console)
        self.read_fault = None
        self.assertTrue(self.lib.restore_local())
        self.assertEqual(self.cache(), self.desc)

    def test_mmc1_tuning_fallback_and_rom_handoff(self):
        sdk = next((ROOT / "sdk").glob("ti-processor-sdk-rtos-*/mcu_plus_sdk*/source"))
        obj = BUILD / "work/obj/a"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "sd"
            # TI's MCU registers use 32-bit addresses. Keep the simulated
            # register blocks in the low, non-PIE portion of the host binary.
            subprocess.run([
                "cc", "-std=c11", "-O2", "-Wall", "-Werror", "-no-pie",
                "-Wno-int-to-pointer-cast", "-DSOC_J722S", "-DBUILD_WKUP_R5",
                "-DENABLE_SCICLIENT_DIRECT", "-I", SRC, "-I", ROOT / "src",
                "-I", obj, "-I", obj / "generated", "-isystem", sdk,
                Path(__file__).with_name("netboot_sd.c"), "-o", exe,
            ], check=True)
            subprocess.run([exe], check=True, timeout=5)

    def test_uart_progress_throttles_both_phases_and_handles_clock_wrap(self):
        now = ct.c_uint32.in_dll(self.lib, "now")
        display = ct.byref(ct.c_char.in_dll(self.lib, "display"))
        unit = 50 << 20
        start = 0xffffff00
        now.value = start
        self.lib.progress_begin(display, b"large", b"rootfs.ext4", 100 * unit)
        for ms, percent in [(499, 1), (500, 1), (1000, 1), (1001, 2), (1300, 4),
                            (1500, 7), (1501, 9), (1502, 100)]:
            now.value = start + ms
            self.lib.progress_advance(display, percent * unit)
        self.assertEqual(re.findall(r"\rrootfs\.ext4 +\[[#-]{20}\] +(\d+)%", self.console),
                         ["0", "1", "2", "9", "100"])
        self.assertIn("50.0/5000.0 MiB 100.00 MiB/s ETA 0m50s", self.console)
        now.value = 10000
        self.lib.progress_verifying(display, False)
        for percent in range(1, 101):
            now.value = 10000 + percent * 500
            self.lib.progress_advance(display, percent * unit)
        self.assertEqual([int(x) for x in re.findall(r"\rSHA-256 CPU +\[[#-]{20}\] +(\d+)%", self.console)],
                         list(range(101)))
        self.assertIn("[########------------]  41% 2050.0/5000.0 MiB 100.00 MiB/s ETA 0m30s",
                      self.console)

    def test_uart_progress_for_changed_files(self):
        self.window = 16
        _, original = deploy.snapshot("netboot", self.options["netboot"][1])
        data = {"tiboot3.bin": original[0], "boot.img": bytes(512 << 10), "rootfs.ext4": bytes(1 << 20)}
        self.desc = deploy.manifest("demo", data)
        self.parts = tuple(data.get(f, b"") for f, _, _ in deploy.SLOTS)
        # Wrap the millisecond clock during the first file.
        now = ct.c_uint32.in_dll(self.lib, "now")
        now.value = 0xfffffe00
        self.assertTrue(self.network())
        output = self.console
        self.assertNotIn("tiboot3.bin", output)
        self.assertEqual(len(re.findall(r"\rSHA-256 CPU +\[#{20}\] 100%[^\r]* OK\r\n", output)), 2)
        for name in ("rootfs.ext4", "boot.img"):
            rows = re.findall(r"\r" + re.escape(name) + r" +\[([#-]{20})\] +(\d+)%", output)
            percentages = [int(percent) for _, percent in rows]
            self.assertEqual((percentages[0], percentages[-1]), (0, 100))
            self.assertEqual(percentages, sorted(set(percentages)))
            for bar, percent in rows:
                self.assertEqual(bar.count("#"), int(percent) // 5)
            self.assertRegex(output, re.escape(name) + r" +\[#{20}\] 100% [\d.]+/[\d.]+ [KM]iB [\d.]+ [KM]iB/s")
        self.assertIn("Downloaded:    1.5 MiB", output)
        seconds = float(re.search(r"Duration: +([\d.]+) s", output)[1])
        self.assertGreater(seconds, 0)
        # The reported duration excludes verification and setup, even at wrap.
        self.assertLess(seconds, ((now.value - 0xfffffe00) & 0xffffffff) / 1000)
        self.assertIn(f"Average speed: {1536 / seconds:.2f} KiB/s", output)
        self.assertLess(output.index("verified and committed"), output.index("Verification:  PASSED"))

    def test_failed_readback_does_not_report_success(self):
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.corrupt_lba = LAYOUT["RAW_LBA"]
        self.assertFalse(self.network())
        self.assertIsNone(self.cache())
        self.assertRegex(self.console, r"\rSHA-256 CPU +\[#{20}\] 100%[^\r]* FAILED\r\n@ERROR SD readback SHA-256 failed")
        self.assertNotIn("Transfer complete", self.console)
        self.assertNotIn("PASSED", self.console)

    def test_interruption_and_recovery(self):
        self.limit = 4
        self.assertFalse(self.lib.restore_local())
        self.assertIsNone(self.cache())
        self.card[128 * 512] ^= 1  # tear one copy of the journal
        self.assertIsNone(self.cache())
        self.limit = None
        self.assertTrue(self.lib.restore_local())
        self.card[256 * 512] ^= 1
        self.assertIsNotNone(self.cache())
        self.card[8192 * 512 + 900] ^= 1
        self.assertIsNone(self.cache())

    @unittest.skipUnless((ROOT / "build/r5-sha256/sd/sd.img").is_file(), "build r5-sha256 first")
    def test_sha256_firmware_only_update_and_reboot(self):
        self.desc, self.parts = self.linux_target()
        self.assertTrue(self.network())
        previous = self.desc, self.parts
        self.writes.clear()
        self.requests.clear()
        self.payload = 1344
        name = "r5-sha256"
        self.desc, self.parts = deploy.snapshot(name, self.options[name][1])
        loader = (ROOT / "build/r5-sha256/sd/stage/boot/tiboot3.bin").read_bytes()
        self.assertEqual(self.parts, (loader, b"", b"", b"", b""))
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 1, deploy.DONE})
        self.assertTrue(all(lba in (LAYOUT["META0"], LAYOUT["META1"]) or
                            LAYOUT["RAW_LBA"] <= lba < lba + n <= LAYOUT["LOCAL_LBA"]
                            for lba, n in self.writes))
        self.assertEqual(self.cache(), self.desc)
        self.assertTrue(self.lib.boot_verified(ct.create_string_buffer(deploy.MANIFEST_SIZE)))
        self.writes.clear()
        self.assertTrue(self.network())
        self.assertEqual(self.writes, [])
        self.desc, self.parts = previous
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 1, deploy.DONE})

    @unittest.skipUnless((ROOT / "build/r5-freertos-dsp/sd/sd.img").is_file(), "build r5-freertos-dsp first")
    def test_project_fat_mounts_same_app_on_partition_one(self):
        name = "r5-freertos-dsp"
        _, sd = self.options[name]
        with sd.open("rb") as f:
            standalone_lba, = struct.unpack_from("<I", f.read(512), 446 + 8)
        fat = f"{sd}@@{standalone_lba * 512}"
        app = subprocess.check_output([MCOPY, "-i", fat, "::app", "-"])
        loader = subprocess.check_output([MCOPY, "-i", fat, "::tiboot3.bin", "-"])
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "sd/sd.img"
            source.parent.mkdir()
            for filename in ("sd.img", "build-info.txt"):
                shutil.copyfile(sd.with_name(filename), source.with_name(filename))
            with redirect_stdout(io.StringIO()):
                self.desc, self.parts = image.prepare(name, source)
        self.assertEqual(self.parts[0], loader)
        project_lba, sectors = struct.unpack_from("<II", self.card, 446 + 8)
        if self.desc.startswith(b"BYAI-v06"):
            server = deploy.Responder(self.key,self.desc,self.parts,False).for_card(len(self.card)//512)
            self.desc, self.parts = server.desc, server.parts
            sectors = len(self.card)//512-project_lba
        start, end = project_lba * 512, (project_lba + sectors) * 512
        self.card[start:start + 16384] = bytes(16384)
        self.assertTrue(self.network())
        self.assertEqual(self.cache(), self.desc)
        self.assertEqual({op for op, _, _ in self.requests}, {0, 1, 4, deploy.DONE})
        raw = LAYOUT["RAW_LBA"] * 512
        self.assertEqual(self.card[raw:raw + len(loader)], loader)
        self.assertEqual(struct.unpack_from("<II", self.card, start + 28), (project_lba, sectors))
        with tempfile.NamedTemporaryFile() as installed:
            installed.write(memoryview(self.card)[start:end])
            installed.flush()
            self.assertEqual(subprocess.check_output([MCOPY, "-i", installed.name, "::app", "-"]), app)

    def test_corrupt_local_source_preserves_current_installation(self):
        before = self.cache()
        self.card[10241 * 512 + 750] ^= 1
        self.assertFalse(self.lib.restore_local())
        self.assertEqual(self.writes, [])
        self.assertEqual(self.cache(), before)

    def test_torn_commit_never_boots_partial_data(self):
        old = self.cache()
        self.limit = 1
        self.assertFalse(self.lib.restore_local())
        self.assertIsNone(self.cache())
        self.card[128 * 512 + 44] ^= 1
        self.assertEqual(self.cache(), old)  # no payload sector was written
        self.limit = None
        self.assertTrue(self.lib.restore_local())
        self.assertNotEqual(self.cache(), old)

    def test_bad_layout_and_authentication(self):
        self.assertFalse(self.lib.layout_ok(100))
        self.card[454] ^= 1
        self.assertFalse(self.lib.layout_ok(len(self.card) // 512))
        self.card[454] ^= 1
        self.assertIsNone(self.cache())
        self.assertTrue(self.lib.layout_ok(len(self.card) // 512))
        self.desc, self.parts = deploy.snapshot("netboot-alt", self.options["netboot-alt"][1])
        self.bad_tag = True
        self.assertFalse(self.network())
        self.assertEqual(self.writes, [])
        self.assertIsNotNone(self.cache())
        self.assertFalse(list(deploy.replies(bytes(deploy.HEADER.size + 32), self.key, self.desc, self.parts, False)))

    def test_only_changed_slots_and_readback(self):
        self.window = 8
        def protected():
            regions = [(0, 1), (LAYOUT["LOCAL_LBA"], LAYOUT["FAT_LBA"]),
                       (LAYOUT["FAT_LBA"], LAYOUT["PROJECT_LBA"])]
            return [hashlib.sha256(memoryview(self.card)[a * 512:b * 512]).digest() for a, b in regions]

        before = protected()
        _, original = deploy.snapshot("netboot", self.options["netboot"][1])
        data = {"tiboot3.bin": original[0], "boot.img": b"A" * 8500, "rootfs.ext4": b"B" * 5000}
        self.desc = deploy.manifest("demo", data)
        self.parts = tuple(data.get(f, b"") for f, _, _ in deploy.SLOTS)
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 4, 5, 6})
        # Neither tiny file lasts 500 ms. Don't replay skipped percentages.
        self.assertEqual(re.findall(r"\rrootfs\.ext4 +\[[#-]+\] +(\d+)%", self.console), ["0", "100"])
        self.assertEqual(re.findall(r"\rboot\.img +\[[#-]+\] +(\d+)%", self.console), ["0", "100"])
        boot, root = LAYOUT["PROJECT_LBA"] * 512, LAYOUT["ROOT_LBA"] * 512
        self.assertEqual(self.card[boot:boot + 8500], data["boot.img"])
        self.assertEqual(self.card[root:root + 5000], data["rootfs.ext4"])
        self.card[root] = 123
        data["boot.img"] = b"C" * 4100
        self.desc = deploy.manifest("demo", data)
        self.parts = tuple(data.get(f, b"") for f, _, _ in deploy.SLOTS)
        self.requests.clear()
        self.assertTrue(self.network())
        self.assertEqual({op for op, _, _ in self.requests}, {0, 4, 6})
        self.assertEqual(self.card[root], 123)
        self.assertEqual(protected(), before)
        self.force = True
        self.parts = (*self.parts[:-1], b"X" * 5000)
        self.assertFalse(self.network())
        # Even a paired server sending valid proofs for the wrong file
        # cannot commit it against the original manifest's file digest.
        self.assertIn("SD readback SHA-256 failed", self.console)
        self.assertIsNone(self.cache())
        self.assertEqual(protected(), before)
