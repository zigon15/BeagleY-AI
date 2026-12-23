"""Wire format, bootstrap provisioning and deployment service for WKUP R5F."""

import errno
import copy
import hashlib
import hmac
import ipaddress
import mmap
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
from collections import deque
from pathlib import Path
from statistics import median

HERE = Path(__file__).resolve().parent
CONFIG = dict(line.split("=", 1) for line in (HERE / "layout.env").read_text().splitlines()
              if line and not line.startswith("#"))
SERVER = CONFIG.pop("SERVER")
PORT = int(CONFIG.pop("PORT"))
LAYOUT = {k: int(v, 0) for k, v in CONFIG.items()}
LAYOUT_TAG = f"Netboot layout: 0x{LAYOUT['DISK_ID']:08x}"
SOURCE_TAG = "Source sd.img SHA-256: "
DATA_TAG = "Netboot payload: RTOS data.img"
DATA_FILE = "data.img"
SPEC_TAG = "Netboot partitions: "
P4_FILE = "p4.img"
P4_OP = 9
# Slot 4 extends to the end of the card. END_LBA only sizes the flash template.
SLOTS = (
    ("tiboot3.bin", "RAW_LBA", "LOCAL_LBA"),
    ("tispl.bin", "TISPL_LBA", "UBOOT_LBA"),
    ("u-boot.img", "UBOOT_LBA", "RAW_LBA"),
    ("boot.img", "PROJECT_LBA", "ROOT_LBA"),
    ("rootfs.ext4", "ROOT_LBA", None),
)
# MBR cards are limited to UINT32_MAX sectors. The receiver validates the
# actual P2 capacity before writing either journal copy.
LIMITS = {file: ((LAYOUT[end] if end else 0xffffffff) - LAYOUT[start]) * 512
          for file, start, end in SLOTS}
HEADER = struct.Struct("<4sII32sQI")  # magic, session, op, build ID, byte offset, mask
PREFIX = struct.Struct("<8s32sI4x")
ARTIFACT = struct.Struct("<Q32s")
MANIFEST_SIZE = PREFIX.size + len(SLOTS) * ARTIFACT.size + 32
REQUEST, REPLY = b"BYQ4", b"BYR4"
BLOCK = 1024
DONE, FAILED, BENCH_DONE = 6, 7, 8
WINDOWS = (8, 16, 32, 64, 128)
DEFAULT_WINDOW = max(WINDOWS)
PAYLOADS = (1024, 1280, 1344)
LARGE_BLOCK = 2
BENCHMARK = 4
MAX_BLOCK = 8
PLAIN_RX = 16
SCRATCH = 32
STREAM = 64
LOOP = 128
GRANT = 256
MAX_CREDIT_PACKETS = 384


def slot_names(data=False, custom=False):
    """P2 has one wire identity. Linux and RTOS cannot both own it."""
    names = tuple(file if end or not data else DATA_FILE for file, _, end in SLOTS)
    return names + (P4_FILE,) if custom else names


def part_index(op):
    return 5 if op == P4_OP else op-1


def uses_data(parts):
    return bool(parts[4] and parts[3] and not parts[1] and not parts[2])


def project_manifest(name, parts, spec):
    """v6 extends the authenticated v4 prefix with P4 and three size/type/policy tuples."""
    import flash
    ranges = flash.project_ranges(spec, LAYOUT["PROJECT_LBA"], 0xffffffff)
    if len(parts) != 6 or bool(parts[1]) != bool(parts[2]):
        raise ValueError("Incomplete project partition set")
    loaders = {slot[0]: data for slot, data in zip(SLOTS[:3], parts) if data}
    body = b"BYAI-v06" + manifest(name, loaders)[8:48+3*ARTIFACT.size]
    for (kind, start, size), (fixed, _, _, _), data in zip(ranges, flash.PARTITION.iter_unpack(spec), parts[3:]):
        if bool(kind) != bool(data) or len(data) > size*512 or len(data) % 512:
            raise ValueError("Invalid partition artifact size")
        flash.check_volume(data[:2048],kind,start,fixed,len(data))
        body += ARTIFACT.pack(len(data), hashlib.sha256(data).digest() if data else b"")
    body += spec
    return body + hashlib.sha256(body).digest()


def read_key(path):
    key = path.read_bytes()
    if len(key) != 32:
        raise ValueError(f"Invalid pairing key: {path}")
    return key


def header(key):
    for name, value in LAYOUT.items():
        print(f"#define {name} {value}U")
    print(f"#define SERVER_IP {int(ipaddress.IPv4Address(SERVER))}U")
    print(f"#define SERVER_PORT {PORT}U")
    print("#define SLOT_BOUNDS {" + ",".join(f"{{{start},{end or 0}}}" for _, start, end in SLOTS) + "}")
    if key is not None:
        print("#define PAIRING_KEY {" + ",".join(map(str, key)) + "}")


def manifest(name, parts):
    if not re.fullmatch(r"[a-zA-Z0-9_.-]{1,31}", name):
        raise ValueError(f"Invalid deployment name: {name}")
    body = PREFIX.pack(b"BYAI-v04", name.encode(), LAYOUT["DISK_ID"])
    project_data = DATA_FILE in parts
    if project_data and ("boot.img" not in parts or
                         any(key in parts for key in ("tispl.bin", "u-boot.img", "rootfs.ext4"))):
        raise ValueError("RTOS data.img requires boot.img and exclusive ownership of P2")
    for filename, limit in zip(slot_names(project_data), LIMITS.values()):
        data = parts.get(filename, b"")
        if (filename in parts and not data) or len(data) > limit:
            raise ValueError(f"Invalid size for {filename}")
        if filename == "tiboot3.bin" and (len(data) < 512 or data[:2] != b"\x30\x82"):
            raise ValueError("Expected a ROM boot image with an X.509 header")
        body += ARTIFACT.pack(len(data), hashlib.sha256(data).digest() if data else b"")
    return body + hashlib.sha256(body).digest()


def provision(image, raw, local):
    with image.open("r+b") as disk:
        for path, name, lbas in [(raw, "netboot", ("META0", "META1")),
                                 (local, "netboot-alt", ("LOCAL_LBA",))]:
            data = path.read_bytes()
            desc = manifest(name, {"tiboot3.bin": data})
            body = (struct.pack("<8sII", b"BYAI-r04", 1, 1) + desc).ljust(480, b"\0")
            record = body + hashlib.sha256(body).digest()
            for lba in lbas:
                disk.seek(LAYOUT[lba] * 512)
                disk.write(record)
            offset = LAYOUT["RAW_LBA"] if path == raw else LAYOUT["LOCAL_LBA"] + 1
            disk.seek(offset * 512)
            disk.write(data)
            disk.seek(offset * 512)
            if disk.read(len(data)) != data:
                raise ValueError(f"Readback failed: {path}")


def compatible(info):
    # Older bundles have no layout tag. Never stamp a P2 loader with a P1 manifest.
    return [line for line in info.splitlines() if line.startswith("Netboot layout:")] == [LAYOUT_TAG]


def display_name(name):
    # Keep stable manifest IDs and command-line names for the built-in images.
    return {"netboot": "Test Firmware (netboot)",
            "netboot-alt": "Recovery Firmware (netboot-alt)"}.get(name, name)


def bundle_source(root, name):
    """Resolve just the selected project, including after a clean or repack."""
    if name in ("netboot", "netboot-alt"):
        path = root / "build/netboot/sd/stage" / ("raw" if name == "netboot" else "local")
    else:
        build = root / "build" / name
        sd = build / "sd/sd.img"
        if sd.is_file():
            # Never fall back to a stale bundle if the current image fails verification.
            return sd if sd.with_name("build-info.txt").is_file() else None
        path = build / "deploy"
    try:
        info = (path / "build-info.txt").read_text()
    except (FileNotFoundError, UnicodeDecodeError):
        return None
    if SOURCE_TAG not in info and compatible(info) and (path / "tiboot3.bin").is_file():
        return path
    return None


def bundles(root):
    """Discover standalone sources, explicit V2 bundles and the two built-in images."""
    options = {}
    names = [p.name for p in sorted((root / "projects").iterdir())
             if p.is_dir() and p.name not in ("netboot", "netboot-alt")]
    for name in [*names, "netboot", "netboot-alt"]:
        source = bundle_source(root, name)
        if source is not None:
            project = "netboot" if name == "netboot-alt" else name
            options[name] = (root / "projects" / project, source)
    return options


def linux_env(data, config):
    """Boot the selected extlinux entry directly: this U-Boot skips inactive P1 on scan."""
    default = re.search(rb"(?im)^[ \t]*default[ \t]+(\S+)", config)
    entries = re.split(rb"(?im)^[ \t]*label[ \t]+(\S+)[^\n]*\n", config)
    labels = dict(zip(entries[1::2], entries[2::2]))
    entry = labels.get(default[1]) if default else next(iter(labels.values()), None)
    if not entry:
        raise ValueError("No default Linux entry in extlinux.conf")

    def field(key):
        value = re.search(rb"(?im)^[ \t]*(?:" + key + rb")[ \t]+([^\r\n]+)", entry)
        if not value:
            raise ValueError(f"Missing {key.decode()} in default Linux entry")
        return value[1].strip()

    kernel, dtb = field(b"linux|kernel"), field(b"fdt")
    if not all(re.fullmatch(rb"[-A-Za-z0-9_./+]+", path) for path in (kernel, dtb)):
        raise ValueError("Unsupported kernel or DTB path in extlinux.conf")
    if re.search(rb"(?im)^[ \t]*(initrd|fdtoverlays)[ \t]", entry):
        raise ValueError("Direct SD boot requires a kernel and DTB without initrd or overlays")
    lines = [line for line in data.splitlines() if not line.startswith((b"uenvcmd=", b"bootargs="))]
    lines += [b"bootargs=" + field(b"append"),
              b"uenvcmd=fatload mmc 1:1 ${kernel_addr_r} " + kernel +
              b" && fatload mmc 1:1 ${fdt_addr_r} " + dtb +
              b" && booti ${kernel_addr_r} - ${fdt_addr_r}"]
    return b"\n".join(lines) + b"\n"


def linux_config(config):
    """Point only the deployed extlinux configuration at the permanent card."""
    # Both Linux roots ship systemd-growfs-root. Asking systemd to start it
    # also handles a new, smaller rootfs installed over a previously grown one.
    grow = b"systemd.wants=systemd-growfs-root.service"
    root = f"root=PARTUUID={LAYOUT['DISK_ID']:08x}-02".encode()

    def boot_args(match):
        line = re.sub(rb"(?<!\S)root=PARTUUID=[0-9a-fA-F]{8}-02(?=\s|$)", root, match[0])
        if root not in line.split():
            raise ValueError("Expected an extlinux root=PARTUUID entry for partition 2")
        return line if grow in line.split() else line + b" " + grow

    updated, count = re.subn(rb"(?im)^[ \t]*append[ \t]+[^\r\n]+", boot_args, config)
    if not count:
        raise ValueError("Missing extlinux append line in boot.img")
    return updated


def linux_boot_image(data):
    """Apply the same Linux settings to a prebuilt V2 bundle supplied without an SD image."""
    mcopy = shutil.which("mcopy") or HERE.parents[1] / "sdk/mtools/usr/bin/mcopy"
    with tempfile.TemporaryDirectory() as tmp:
        image = Path(tmp) / "boot.img"
        image.write_bytes(data)
        cmd = [mcopy, "-i", image]
        path = "::/extlinux/extlinux.conf"
        config = subprocess.check_output([*cmd, path, "-"])
        updated = linux_config(config)
        env = dict(os.environ, TZ="UTC", SOURCE_DATE_EPOCH="946684800")
        if updated != config:
            subprocess.run([*cmd, "-o", "-", path], input=updated, env=env, check=True)
        uenv = "::/uEnv.txt"
        original = subprocess.run([*cmd, uenv, "-"], capture_output=True).stdout
        environment = linux_env(original, updated)
        if environment != original:
            subprocess.run([*cmd, "-o", "-", uenv], input=environment, env=env, check=True)
        if (subprocess.check_output([*cmd, path, "-"]) != updated or
                subprocess.check_output([*cmd, uenv, "-"]) != environment):
            raise ValueError("Failed to verify deployment boot configuration")
        return image.read_bytes()


def verify_checksum(info, path, digest):
    entries = [line for line in info.splitlines() if line.endswith(f"  {path.name}")]
    if entries != [f"{digest}  {path.name}"]:
        raise ValueError(f"Missing, duplicate or incorrect checksum: {path}")


def snapshot(name, folder):
    """Resolve a discovery result while the project lock is held."""
    if folder.name == "sd.img":
        # The SDK also runs deploy.py directly for provisioning, without a package.
        from .image import prepare
        return prepare(name, folder)
    return read_bundle(name, folder)


def read_bundle(name, folder):
    info = (folder / "build-info.txt").read_text()
    if not compatible(info):
        raise ValueError(f"Incompatible or missing netboot layout in {folder}/build-info.txt; expected {LAYOUT_TAG}")
    parts = {}
    project_data = DATA_TAG in info.splitlines()
    forbidden = "rootfs.ext4" if project_data else DATA_FILE
    if (folder / forbidden).exists() or any(line.endswith(f"  {forbidden}") for line in info.splitlines()):
        raise ValueError("Conflicting or undeclared P2 artifact")
    if project_data and not (folder / DATA_FILE).is_file():
        raise ValueError("Missing RTOS data.img")
    layouts = [line[len(SPEC_TAG):] for line in info.splitlines() if line.startswith(SPEC_TAG)]
    if layouts and (len(layouts) != 1 or not re.fullmatch("[0-9a-f]{48}", layouts[0])):
        raise ValueError("Malformed project layout")
    spec = bytes.fromhex(layouts[0]) if layouts else None
    names = slot_names(project_data, bool(spec))
    if not spec and (folder / P4_FILE).exists():
        raise ValueError("P4 requires a project layout")
    for i, filename in enumerate(names):
        limit = LIMITS["rootfs.ext4"] if spec and i >= 3 else LIMITS[SLOTS[i][0]]
        path = folder / filename
        if not path.exists() and not any(line.endswith(f"  {filename}") for line in info.splitlines()):
            continue
        if not path.is_file() or not 0 < path.stat().st_size <= limit:
            raise ValueError(f"Bad size: {path}")
        # Converted files are published by directory rename. A mapping pins
        # that inode for active sessions, even after the next repack. Snapshot
        # manually supplied bundles separately; they may be rewritten in place.
        if i >= 4:
            with path.open("rb") as src:
                if SOURCE_TAG in info:
                    data = mmap.mmap(src.fileno(), 0, access=mmap.ACCESS_READ)
                else:
                    with tempfile.TemporaryFile(dir=folder.parent) as copy:
                        shutil.copyfileobj(src, copy, 4 << 20)
                        copy.flush()
                        data = mmap.mmap(copy.fileno(), 0, access=mmap.ACCESS_READ)
            data = memoryview(data)
        else:
            data = path.read_bytes()
        verify_checksum(info, path, hashlib.sha256(data).hexdigest())
        parts[filename] = data
    # Converted artifacts are already final: serve exactly the bytes in build-info.
    if "rootfs.ext4" in parts and SOURCE_TAG not in info and not spec:
        if "boot.img" not in parts:
            raise ValueError("Linux rootfs.ext4 requires a boot.img with extlinux configuration")
        parts["boot.img"] = linux_boot_image(parts["boot.img"])
    ordered = tuple(parts.get(file, b"") for file in names)
    if spec and (project_data != uses_data(ordered) or (ordered[1] and spec[12] != 0x83)):
        raise ValueError("Project boot chain and P2 contents disagree")
    return (project_manifest(name, ordered, spec) if spec else manifest(name, parts)), ordered


class Responder:
    """One immutable build, authenticated in chunks before each SD write."""

    def __init__(self, key, desc, parts, force, window=DEFAULT_WINDOW, block_size=BLOCK, inflight_kib=0):
        if window not in WINDOWS or block_size not in PAYLOADS:
            raise ValueError("Unsupported transfer geometry")
        self.mac = hmac.new(key, digestmod="sha256")
        self.desc, self.build = desc, desc[-32:]
        self.parts = tuple(memoryview(part) for part in parts)
        self.force, self.window, self.block_size = int(force), window, block_size
        self.inflight_kib = inflight_kib

    def for_card(self, blocks):
        if not self.desc.startswith(b"BYAI-v06"):
            return self
        import flash
        spec = self.desc[288:312]
        if not blocks:
            raise ValueError("Custom layouts require a Boot Manager with project layout support")
        ranges = flash.project_ranges(spec, LAYOUT["PROJECT_LBA"], blocks)
        parts = list(self.parts)
        for i, (kind, start, size) in enumerate(ranges):
            seed = parts[i+3]
            if len(seed) > size*512:
                raise ValueError("Project image exceeds card capacity")
            if kind == 12 and struct.unpack_from("<I", seed, 32)[0] != size:
                parts[i+3] = memoryview(flash.grow_fat32(seed, start, size))
        if all(a is b for a, b in zip(parts, self.parts)):
            return self
        instance = copy.copy(self)
        instance.parts = tuple(parts)
        name = self.desc[8:40].split(b"\0")[0].decode("ascii")
        instance.desc = project_manifest(name, instance.parts, spec)
        instance.build = instance.desc[-32:]
        return instance

    def data_op(self, op):
        return 1 <= op <= 5 or (op == P4_OP and len(self.parts) == 6)

    def sign(self, data):
        mac = self.mac.copy()
        mac.update(data)
        return mac.digest()

    def request(self, packet):
        if len(packet) != HEADER.size + 32:
            return None
        body = packet[:-32]
        if not hmac.compare_digest(packet[-32:], self.sign(body)):
            return None
        magic, session, op, build, offset, mask = HEADER.unpack(body)
        grant = self.data_op(op-GRANT)
        if magic != (b"BYQ5" if grant else REQUEST):
            return None
        if op == 0:
            capacity = (mask >> 8) & 255  # KiB per receive buffer
            mode = mask & (0xff ^ STREAM)
            sample = mask >> 16
            if ((offset and not LAYOUT["END_LBA"] <= offset <= 0xffffffff) or any(build) or capacity not in WINDOWS
                    or (sample and (mode not in (BENCHMARK, BENCHMARK | PLAIN_RX, BENCHMARK | SCRATCH | LOOP)
                                    or sample not in (64, 256, 1024)))
                    or mode not in (0, BENCHMARK, BENCHMARK | PLAIN_RX, BENCHMARK | SCRATCH,
                                    BENCHMARK | SCRATCH | LOOP)):
                return None
            window = min(self.window, capacity if self.block_size == BLOCK else capacity // 2)
            if window not in WINDOWS:
                return None
            flags = self.force | (window << 8) | mode | (sample << 16) | (mask & STREAM)
            if flags & STREAM and self.inflight_kib:
                cap = max(1, min(31, self.inflight_kib * 1024 // (window * self.block_size)))
                flags |= cap << 27
            if self.block_size == 1280:
                flags |= LARGE_BLOCK
            elif self.block_size == 1344:
                flags |= MAX_BLOCK
            return session, op, offset, flags
        if build != self.build:
            return None
        block = self.block_size
        if grant:
            if not 1 <= mask <= 64 or offset % block or offset >= len(self.parts[part_index(op-GRANT)]):
                return None
        elif self.data_op(op):
            # A logical window may span several 32-bit selective requests.
            if offset % block or not 0 < mask < 1 << min(self.window, 32):
                return None
            if offset + (mask.bit_length() - 1) * block >= len(self.parts[part_index(op)]):
                return None
        elif op not in (DONE, FAILED, BENCH_DONE) or offset or mask:
            return None
        return session, op, offset, mask

    def packets(self, request, transfer=None):
        session, op, offset, mask = request
        block = self.block_size
        if op & GRANT:
            slot = op - GRANT
            size = len(self.parts[part_index(slot)])
            if not transfer or transfer.block != block or not transfer.accepts(request, size):
                return
            # Reuse the exact v4 payload/proof encoder, including final tails.
            stop = min(transfer.total(size), offset + mask * transfer.window * block)
            step = min(transfer.window, 32)
            for pos in range(offset, stop, step * block):
                n = min(step, (stop - pos + block - 1) // block)
                yield from self.packets((session, slot, pos, (1 << n) - 1), transfer)
            return
        if not self.data_op(op):
            packet = HEADER.pack(REPLY, session, op, self.build, 0, mask)
            if not op:
                packet += self.desc
            yield 0, packet + self.sign(packet)
            return
        data = self.parts[part_index(op)]
        if not transfer or transfer.block != block or not transfer.accepts(request, len(data)):
            return
        chunk = transfer.window * block
        total = transfer.total(len(data))
        while mask:
            bit = mask & -mask
            mask ^= bit
            pos = offset + (bit.bit_length() - 1) * block
            payload = data[pos:pos + block]
            if pos % chunk == 0:
                # First packet (including selective retries): authenticate the
                # session, slot, build, byte offset, exact length and SHA-256.
                size = min(chunk, total - pos)
                proof = HEADER.pack(REPLY, session, op, self.build, pos, size)
                proof += hashlib.sha256(data[pos:pos + size]).digest()
                yield pos, proof + self.sign(proof) + payload
            else:
                yield pos, HEADER.pack(REPLY, session, op, self.build, pos, 0) + payload


def replies(request, key, desc, parts, force, window=DEFAULT_WINDOW, block_size=BLOCK, *, transfer=None):
    """Single-request adapter used by the in-memory board simulator."""
    server = Responder(key, desc, parts, force, window, block_size)
    parsed = server.request(request)
    if parsed:
        for _, packet in server.packets(parsed, transfer):
            yield packet


class TransferProgress:
    """Track unique payload bytes for one board's deployment session."""

    def __init__(self, session, flags, project_data=False):
        self.session = session
        self.names = slot_names(project_data, True)
        self.flags = flags
        self.block = 1344 if flags & MAX_BLOCK else 1280 if flags & LARGE_BLOCK else BLOCK
        self.window = (flags >> 8) & 255
        self.benchmark = bool(flags & BENCHMARK)
        self.files = {}
        self.file_times = {}
        self.sent = 0
        self.packets = self.repeats = self.requests = self.duplicate_requests = self.proofs = 0
        # Keep a bounded sample even during multi-GiB transfers.
        self.gaps = deque(maxlen=65536)
        self.max_gap = 0
        self.started = self.last_request = self.last_send = None
        self.preparation = self.pacing = 0
        self.batches = self.batched_packets = self.sending = 0

    def total(self, size):
        mib = (self.flags >> 16) & 0x7ff or 8
        if self.flags & SCRATCH:
            chunk = self.window * self.block
            limit = min(size, (mib if self.flags & LOOP else 1) << 20)
            return size if size <= 1 << 20 else limit // chunk * chunk
        # Match the board's read-only sample, rounded down to a whole datagram.
        return min(size, (mib << 20) // self.block * self.block) if self.benchmark else size

    def accepts(self, request, size):
        session, op, offset, mask = request
        block = self.block
        last = offset + (mask.bit_length() - 1) * block
        chunk = self.window * block
        if op & GRANT:
            cap = self.flags >> 27 or 64
            return (self.session == session and bool(self.flags & STREAM) and
                    0 < mask <= cap and mask * self.window <= MAX_CREDIT_PACKETS and
                    offset % chunk == 0 and offset + (mask - 1) * chunk < self.total(size))
        return (self.session == session and mask.bit_length() <= self.window and
                last < self.total(size) and offset // chunk == last // chunk)

    def requested(self, op, offset, mask, now):
        if self.started is None:
            self.started = now
        else:
            gap = now - self.last_request
            self.max_gap = max(self.max_gap, gap)
            self.gaps.append(gap)
        self.last_request = now
        self.requests += 1
        grant = op & GRANT
        op &= ~GRANT
        self.file_times.setdefault(op, [now, now])
        if op in self.files:
            seen = self.files[op][1]
            if grant:
                first = offset // self.block
                repeated = all(seen[first:first + mask * self.window])
            else:
                repeated = all(seen[offset // self.block + i] for i in range(mask.bit_length()) if mask & (1 << i))
            if repeated:
                self.duplicate_requests += 1

    def record(self, client, op, pos, total, now):
        self.last_send = now
        self.file_times[op][1] = now
        self.packets += 1
        if pos % (self.window * self.block) == 0:
            self.proofs += 1
        if op not in self.files:
            from tqdm import tqdm

            # A partially constructed tqdm cannot be closed safely on Ctrl-C.
            mask = signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGINT})
            try:
                bar = tqdm(desc=f"{client}: {self.names[part_index(op)]}", total=total, unit="B",
                           unit_scale=True, dynamic_ncols=True, file=sys.stdout,
                           bar_format="{l_bar}{bar}| {n_fmt}B/{total_fmt}B [{elapsed}<{remaining}, {rate_fmt}]")
                self.files[op] = bar, bytearray((total + self.block - 1) // self.block)
            finally:
                signal.pthread_sigmask(signal.SIG_SETMASK, mask)

        # The board may retry any subset of a window, including the final block.
        bar, seen = self.files[op]
        block = pos // self.block
        if seen[block]:
            self.repeats += 1
            return
        seen[block] = 1
        size = min(self.block, total - pos)
        self.sent += size
        bar.update(size)
        if bar.n == total:
            bar.close()

    def close(self):
        for bar, _ in self.files.values():
            bar.close()

    def summary(self, confirmed, detailed):
        elapsed = (self.last_send - self.started) / 1e9
        rate = self.sent / (1 << 20) / max(elapsed, 1e-9)
        text = f"{self.sent / (1 << 20):.2f} MiB in {elapsed:.3f}s ({rate:.2f} MiB/s)"
        if detailed:
            gaps = sorted(self.gaps) or [0]
            average = (self.last_request - self.started) / max(1, self.requests - 1)
            for op, (start, end) in self.file_times.items():
                size = self.files[op][0].n
                text += f"\n  {self.names[part_index(op)]}: {size / (1<<20) / max((end-start)/1e9, 1e-9):.2f} MiB/s"
            text += f"\n  {self.proofs} authenticated chunk hashes sent (including retries)"
            text += (f"\n  {self.requests} requests ({self.duplicate_requests} repeats), "
                     f"{self.packets} packets ({self.repeats} retransmitted, {100*self.repeats/self.packets:.2f}%)"
                     f"\n  Request gaps avg/p50/p95/max (ms): {average/1e6:.3f}/"
                     f"{median(gaps)/1e6:.3f}/{gaps[(len(gaps)*95-1)//100]/1e6:.3f}/{self.max_gap/1e6:.3f}"
                     f"\n  UDP segmentation: {self.batched_packets} packets in {self.batches} batches"
                     f"\n  Generation {self.preparation/1e9:.3f}s, sending {self.sending/1e9:.3f}s, pacing {self.pacing/1e9:.3f}s, "
                     f"final confirmation {(confirmed-self.last_send)/1e9:.3f}s")
        return text


def packet_groups(packets, block, batch, batch_size=32):
    """Group full-size data frames from one selective request (at most 32).

    Send the proof immediately. It has an extra 64 bytes and cannot share
    the segmentation size of the following packets. Keep short tails separate.
    """
    group = []
    for pos, packet in packets:
        if batch and len(packet) == HEADER.size + block:
            group.append((pos, packet))
            if len(group) == batch_size:
                yield group
                group = []
        else:
            if group:
                yield group
                group = []
            yield [(pos, packet)]
    if group:
        yield group


def send_group(sock, peer, group, progress):
    """One Linux UDP_SEGMENT sendmsg, or ordinary datagrams on older paths."""
    if len(group) > 1:
        packets = [packet for _, packet in group]
        # Linux <linux/udp.h>; some Python versions omit UDP_SEGMENT.
        segment = (socket.IPPROTO_UDP, getattr(socket, "UDP_SEGMENT", 103),
                   struct.pack("=H", len(packets[0])))
        try:
            sock.sendmsg(packets, [segment], 0, peer)
        except OSError as error:
            if error.errno not in (errno.EINVAL, errno.ENOPROTOOPT, errno.EOPNOTSUPP,
                                   errno.EMSGSIZE, errno.EIO, errno.ENOSYS):
                raise
            # The kernel rejected the entire message. Retry it once unbatched.
            for packet in packets:
                sock.sendto(packet, peer)
            return False
        progress.batches += 1
        progress.batched_packets += len(group)
    else:
        sock.sendto(group[0][1], peer)
    return True


def serve(name, latest, network, *, pace_us=0, stats=False, batch=True, batch_size=32, rate_mbps=0):
    """Pin each session to the immutable responder that supplied its manifest."""
    # Firmware builds also run this module with plain Python for header/provision.
    from tqdm import tqdm

    clock = time.perf_counter_ns
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        batch = batch and not pace_us and sys.platform == "linux" and hasattr(sock, "sendmsg")
        sock.bind((SERVER, PORT))
        server = latest()
        print(f"Serving {display_name(name)} {server.build.hex()} on {SERVER}:{PORT}/udp"
              f"{' (forced)' if server.force else ''}. Pacing {pace_us} us. Ctrl-C stops serving.", flush=True)
        active = {}
        runs = {}
        try:
            while True:
                # Only live sessions should retain old images while recvfrom blocks.
                server = None
                request, peer = sock.recvfrom(2048)
                client = peer[0]
                if ipaddress.IPv4Address(client) not in network:
                    continue
                received = clock()
                server, progress = active.get(peer, (None, None))
                if server is None:
                    server = latest()
                parsed = server.request(request)
                if not parsed:
                    continue
                session, op, offset, mask = parsed
                if not op:
                    # The board retries manifests for 4 x 500 ms. A reboot can
                    # reuse a session ID after a lost completion datagram.
                    if (progress is None or progress.session != session or progress.flags != mask or
                            received - progress.last_request > 2_000_000_000):
                        if progress is not None:
                            progress.close()
                            server = latest()
                        try:
                            if not mask & BENCHMARK:
                                server = server.for_card(offset)
                        except (ValueError, struct.error) as error:
                            active.pop(peer, None)
                            tqdm.write(f"@WARN {client}: {error}")
                            continue
                        progress = TransferProgress(session, mask, uses_data(server.parts))
                        progress.last_request = received
                        active[peer] = server, progress
                        tqdm.write(f"{client}: requested manifest (v{5 if mask & STREAM else 4}, "
                                    f"{progress.window} x {progress.block} bytes)")
                elif progress is None or progress.session != session:
                    continue
                elif op & GRANT or server.data_op(op):
                    op &= ~GRANT
                    size = len(server.parts[part_index(op)])
                    if not progress.accepts(parsed, size):
                        continue
                    total = progress.total(size)
                    progress.requested(parsed[1], offset, mask, received)
                elif op != FAILED and (op == BENCH_DONE) != progress.benchmark:
                    continue
                ready = clock()
                for group in packet_groups(server.packets(parsed, progress), progress.block, batch, batch_size):
                    progress.preparation += clock() - ready
                    if (pace_us or rate_mbps) and server.data_op(op) and progress.last_send is not None:
                        start = clock()
                        deadline = progress.last_send + (progress.delay if rate_mbps else pace_us * 1000)
                        # Sleeping for tens of microseconds overshoots significantly on Linux.
                        if deadline - start > 200_000:
                            time.sleep((deadline - start - 100_000) / 1e9)
                        while clock() < deadline:
                            pass
                        progress.pacing += clock() - start
                    start = clock()
                    if not send_group(sock, peer, group, progress):
                        batch = False
                        tqdm.write("@WARN UDP segmentation unavailable; using individual datagrams.")
                    finished = clock()
                    progress.sending += finished - start
                    if op in (DONE, FAILED, BENCH_DONE):
                        del active[peer]
                        progress.close()
                        if op == FAILED:
                            action = "benchmark" if progress.benchmark else "installation"
                            tqdm.write(f"{client}: {action} failed")
                            if stats and progress.sent:
                                tqdm.write(progress.summary(finished, True))
                        elif progress.sent:
                            label = "Benchmark complete" if op == BENCH_DONE else "Installation confirmed"
                            if progress.flags & LOOP:
                                label += " (SD scratch loop)"
                            elif progress.flags & SCRATCH:
                                label += " (SD scratch)"
                            elif op == BENCH_DONE:
                                label += " (plain RX)" if progress.flags & PLAIN_RX else " (profiled RX)"
                            result = progress.summary(finished, stats)
                            if stats:
                                key_id = (peer, server.build, op, progress.sent, progress.flags, batch)
                                samples = runs.setdefault(key_id, deque(maxlen=3))
                                samples.append((finished - progress.started) / 1e9)
                                if len(samples) == 3:
                                    result += f"\n  Last 3 runs: median {median(samples):.3f}s including confirmation"
                            details = "".join(f"-{{I}} {line.strip()}\r\n" for line in result.splitlines())
                            tqdm.write(f"@INFO {client}: {label}:\r\n{details}-COMPLETE\r\n\r\n", end="")
                        else:
                            tqdm.write(f"{client}: cached build matches. No transfer needed.")
                        if not active:
                            tqdm.write("Waiting for next request...")
                    elif op:
                        if rate_mbps:
                            progress.delay = len(group) * progress.block * 8000 // rate_mbps
                        for pos, _ in group:
                            progress.record(client, op, pos, total, finished)
                    ready = clock()
        finally:
            for _, progress in active.values():
                progress.close()


if __name__ == "__main__":
    if sys.argv[1] == "header":
        header(read_key(Path(sys.argv[2])))
    elif sys.argv[1] == "layout":
        header(None)
    elif sys.argv[1] == "provision":
        provision(*map(Path, sys.argv[2:]))
