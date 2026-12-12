"""Wire format, bootstrap provisioning and deployment service for WKUP R5F."""

import hashlib
import hmac
import ipaddress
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
# The same compact seed must fit every card. Linux owns the expanded P2 tail;
# its runtime size never affects artifact lengths, checksums or cache hits.
SLOTS = (
    ("tiboot3.bin", "RAW_LBA", "LOCAL_LBA"),
    ("tispl.bin", "TISPL_LBA", "UBOOT_LBA"),
    ("u-boot.img", "UBOOT_LBA", "RAW_LBA"),
    ("boot.img", "PROJECT_LBA", "ROOT_LBA"),
    ("rootfs.ext4", "ROOT_LBA", "END_LBA"),
)
LIMITS = {filename: (LAYOUT[end] - LAYOUT[start]) * 512 for filename, start, end in SLOTS}
HEADER = struct.Struct("<4sII32sII")  # magic, session, operation, build ID, offset, mask
BLOCK = 1024
WINDOW = 8
DONE, FAILED, BENCH_DONE = 6, 7, 8
WINDOWS = (8, 16, 32, 64, 128)
DEFAULT_WINDOW = max(WINDOWS)
PAYLOADS = (1024, 1280)
CAPS = 0x4e420000  # authenticated BYQ1 manifest extension, accepted by old servers
LARGE_BLOCK = 2
BENCHMARK = 4
CHUNK_AUTH = 8
# Older servers ignore the build ID on manifest requests but reject new
# capability bits. Advertise v3 in that unused field; the signed reply opts in.
V3_OFFER = b"BYQ3".ljust(32, b"\0")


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
    print("#define SLOT_BOUNDS {" + ",".join(f"{{{start},{end}}}" for _, start, end in SLOTS) + "}")
    print("#define PAIRING_KEY {" + ",".join(map(str, key)) + "}")


def manifest(name, parts):
    if not re.fullmatch(r"[a-zA-Z0-9_.-]{1,31}", name):
        raise ValueError(f"Invalid deployment name: {name}")
    # The wire format is unchanged. The layout ID distinguishes incompatible cards.
    body = struct.pack("<8s32sI", b"BYAI-v01", name.encode(), LAYOUT["DISK_ID"])
    for filename, _, _ in SLOTS:
        data = parts.get(filename, b"")
        if (filename in parts and not data) or len(data) > LIMITS[filename]:
            raise ValueError(f"Invalid size for {filename}")
        if filename == "tiboot3.bin" and (len(data) < 512 or not data.startswith(b"\x30\x82")):
            raise ValueError("Expected a ROM boot image with an X.509 header")
        body += struct.pack("<I32s", len(data), hashlib.sha256(data).digest() if data else b"")
    return body + hashlib.sha256(body).digest()


def provision(image, raw, local):
    with image.open("r+b") as disk:
        for path, name, lbas in [(raw, "netboot", ("META0", "META1")),
                                 (local, "netboot-alt", ("LOCAL_LBA",))]:
            data = path.read_bytes()
            desc = manifest(name, {"tiboot3.bin": data})
            body = struct.pack("<8sII256s208x", b"BYAI-rec", 1, 1, desc)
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
    for filename, _, _ in SLOTS:
        path = folder / filename
        if not path.exists() and not any(line.endswith(f"  {filename}") for line in info.splitlines()):
            continue
        if not path.is_file() or not 0 < path.stat().st_size <= LIMITS[filename]:
            raise ValueError(f"Bad size: {path}")
        data = path.read_bytes()
        verify_checksum(info, path, hashlib.sha256(data).hexdigest())
        parts[filename] = data
    # Converted artifacts are already final: serve exactly the bytes in build-info.
    if "rootfs.ext4" in parts and SOURCE_TAG not in info:
        if "boot.img" not in parts:
            raise ValueError("Linux rootfs.ext4 requires a boot.img with extlinux configuration")
        parts["boot.img"] = linux_boot_image(parts["boot.img"])
    return manifest(name, parts), tuple(parts.get(file, b"") for file, _, _ in SLOTS)


class Responder:
    """One immutable build. All versions share the authenticated manifest and disk format."""

    def __init__(self, key, desc, parts, force, window=DEFAULT_WINDOW, block_size=BLOCK, *, packet_auth=False):
        if window not in WINDOWS or block_size not in PAYLOADS:
            raise ValueError("Unsupported transfer geometry")
        self.mac = hmac.new(key, digestmod="sha256")
        self.desc, self.build = desc, desc[-32:]
        self.parts = tuple(memoryview(part) for part in parts)
        self.force, self.window, self.block_size = int(force), window, block_size
        self.packet_auth = packet_auth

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
        if magic not in (b"BYQ1", b"BYQ2", b"BYQ3"):
            return None
        if op == 0 and magic == b"BYQ1" and not offset:
            flags = self.force
            if mask:
                capacity = (mask >> 8) & 255
                if mask & 0xffff00fb != CAPS or capacity not in WINDOWS:
                    return None
                # Capacity is advertised in KiB per buffer. Keep sector alignment
                # and only choose power-of-two packet counts that fit.
                window = min(self.window, capacity)
                if self.block_size == 1280:
                    if capacity == 8:
                        return session, op, 0, flags, BLOCK, b"BYR1"
                    window = min(window, capacity // 2)
                    flags |= LARGE_BLOCK
                flags |= CAPS | (window << 8) | (mask & BENCHMARK)
                if build == V3_OFFER and not self.packet_auth:
                    flags |= CHUNK_AUTH
            return session, op, 0, flags, BLOCK, b"BYR1"
        if build != self.build or (magic == b"BYQ3" and self.packet_auth):
            return None
        legacy = magic == b"BYQ1"
        block = BLOCK if legacy else self.block_size
        if 1 <= op <= len(self.parts):
            # A logical window may span several 32-bit selective requests.
            if offset % block or not 0 < mask < 1 << (WINDOW if legacy else min(self.window, 32)):
                return None
            if offset + (mask.bit_length() - 1) * block >= len(self.parts[op - 1]):
                return None
        elif op not in (DONE, FAILED, BENCH_DONE) or offset or mask:
            return None
        return session, op, offset, mask, block, b"BYR" + magic[3:]

    def packets(self, request, transfer=None):
        session, op, offset, mask, block, magic = request
        if op == 0 or op > len(self.parts):
            packet = HEADER.pack(magic, session, op, self.build, 0, mask)
            if not op:
                packet += self.desc
            yield 0, packet + self.sign(packet)
            return
        data = self.parts[op - 1]
        if magic == b"BYR3":
            if not transfer or not transfer.accepts(request, len(data)):
                return
            chunk = transfer.window * block
            total = transfer.total(len(data))
        while mask:
            bit = mask & -mask
            mask ^= bit
            pos = offset + (bit.bit_length() - 1) * block
            payload = data[pos:pos + block]
            if magic != b"BYR3":
                packet = HEADER.pack(magic, session, op, self.build, pos, 0) + payload
                yield pos, packet + self.sign(packet)
            elif pos % chunk == 0:
                # First packet (including selective retries): authenticate the
                # session, slot, build, byte offset, exact length and SHA-256.
                size = min(chunk, total - pos)
                proof = HEADER.pack(magic, session, op, self.build, pos, size)
                proof += hashlib.sha256(data[pos:pos + size]).digest()
                yield pos, proof + self.sign(proof) + payload
            else:
                yield pos, HEADER.pack(magic, session, op, self.build, pos, 0) + payload


def replies(request, key, desc, parts, force, window=DEFAULT_WINDOW, block_size=BLOCK, *, transfer=None,
            packet_auth=False):
    """Single-request adapter used by the in-memory board simulator."""
    server = Responder(key, desc, parts, force, window, block_size, packet_auth=packet_auth)
    parsed = server.request(request)
    if parsed:
        for _, packet in server.packets(parsed, transfer):
            yield packet


class TransferProgress:
    """Track unique payload bytes for one board's deployment session."""

    def __init__(self, session, flags):
        self.session = session
        self.flags = flags
        self.block = 1280 if flags & LARGE_BLOCK else BLOCK
        self.window = (flags >> 8) & 255 or WINDOW
        self.benchmark = bool(flags & BENCHMARK)
        self.version = 3 if flags & CHUNK_AUTH else 2 if flags & CAPS else 1
        self.magic = f"BYR{self.version}".encode()
        self.files = {}
        self.file_times = {}
        self.sent = 0
        self.packets = self.repeats = self.requests = self.duplicate_requests = self.proofs = 0
        # A full card image at eight packets per request fits in this sample.
        # Cap memory if an interrupted board repeatedly requests the same data.
        self.gaps = deque(maxlen=65536)
        self.max_gap = 0
        self.started = self.last_request = self.last_send = None
        self.preparation = self.pacing = 0

    def total(self, size):
        # Match the board's read-only sample, rounded down to a whole datagram.
        return min(size, (8 << 20) // self.block * self.block) if self.benchmark else size

    def accepts(self, request, size):
        session, _, offset, mask, block, magic = request
        last = offset + (mask.bit_length() - 1) * block
        chunk = self.window * block
        return (self.session == session and self.magic == magic and self.block == block and
                mask.bit_length() <= self.window and last < self.total(size) and
                (self.version != 3 or offset // chunk == last // chunk))

    def requested(self, op, offset, mask, now):
        if self.started is None:
            self.started = now
        else:
            gap = now - self.last_request
            self.max_gap = max(self.max_gap, gap)
            self.gaps.append(gap)
        self.last_request = now
        self.requests += 1
        self.file_times.setdefault(op, [now, now])
        if op in self.files:
            seen = self.files[op][1]
            if all(seen[offset // self.block + i] for i in range(mask.bit_length()) if mask & (1 << i)):
                self.duplicate_requests += 1

    def record(self, client, op, pos, total, now):
        self.last_send = now
        self.file_times[op][1] = now
        self.packets += 1
        if self.version == 3 and pos % (self.window * self.block) == 0:
            self.proofs += 1
        if op not in self.files:
            from tqdm import tqdm

            # A partially constructed tqdm cannot be closed safely on Ctrl-C.
            mask = signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGINT})
            try:
                bar = tqdm(desc=f"{client}: {SLOTS[op - 1][0]}", total=total, unit="B",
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
                text += f"\n  {SLOTS[op-1][0]}: {size / (1<<20) / max((end-start)/1e9, 1e-9):.2f} MiB/s"
            if self.version == 3:
                text += f"\n  {self.proofs} authenticated chunk hashes sent (including retries)"
            text += (f"\n  {self.requests} requests ({self.duplicate_requests} repeats), "
                     f"{self.packets} packets ({self.repeats} retransmitted, {100*self.repeats/self.packets:.2f}%)"
                     f"\n  Request gaps avg/p50/p95/max (ms): {average/1e6:.3f}/"
                     f"{median(gaps)/1e6:.3f}/{gaps[(len(gaps)*95-1)//100]/1e6:.3f}/{self.max_gap/1e6:.3f}"
                     f"\n  Generation {self.preparation/1e9:.3f}s, pacing {self.pacing/1e9:.3f}s, "
                     f"final confirmation {(confirmed-self.last_send)/1e9:.3f}s")
        return text


def serve(name, latest, network, *, pace_us=0, stats=False):
    """Pin each session to the immutable responder that supplied its manifest."""
    # Firmware builds also run this module with plain Python for header/provision.
    from tqdm import tqdm

    clock = time.perf_counter_ns
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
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
                session, op, offset, mask, block, magic = parsed
                if not op:
                    # The board retries manifests for 4 x 500 ms. A reboot can
                    # reuse a session ID after a lost completion datagram.
                    if (progress is None or progress.session != session or progress.flags != mask or
                            received - progress.last_request > 2_000_000_000):
                        if progress is not None:
                            progress.close()
                            server = latest()
                        progress = TransferProgress(session, mask)
                        progress.last_request = received
                        active[peer] = server, progress
                        tqdm.write(f"{client}: requested manifest (v{progress.version}, "
                                    f"{progress.window} x {progress.block} bytes)")
                elif (progress is None or progress.session != session or progress.block != block or
                      magic != progress.magic):
                    continue
                elif op <= len(server.parts):
                    size = len(server.parts[op - 1])
                    if not progress.accepts(parsed, size):
                        continue
                    total = progress.total(size)
                    progress.requested(op, offset, mask, received)
                elif op != FAILED and (op == BENCH_DONE) != progress.benchmark:
                    continue
                ready = clock()
                for pos, packet in server.packets(parsed, progress):
                    progress.preparation += clock() - ready
                    if pace_us and 1 <= op <= len(server.parts) and progress.last_send is not None:
                        start = clock()
                        deadline = progress.last_send + pace_us * 1000
                        # Sleeping for tens of microseconds overshoots significantly on Linux.
                        if deadline - start > 200_000:
                            time.sleep((deadline - start - 100_000) / 1e9)
                        while clock() < deadline:
                            pass
                        progress.pacing += clock() - start
                    sock.sendto(packet, peer)
                    if op in (DONE, FAILED, BENCH_DONE):
                        finished = clock()
                        del active[peer]
                        progress.close()
                        if op == FAILED:
                            action = "benchmark" if progress.benchmark else "installation"
                            tqdm.write(f"{client}: {action} failed")
                            if stats and progress.sent:
                                tqdm.write(progress.summary(finished, True))
                        elif progress.sent:
                            label = "Benchmark complete" if op == BENCH_DONE else "Installation confirmed"
                            tqdm.write(f"{client}: {label}: {progress.summary(finished, stats)}")
                            if stats:
                                key_id = (peer, server.build, op, progress.sent, progress.block,
                                          progress.window, progress.version)
                                samples = runs.setdefault(key_id, deque(maxlen=3))
                                samples.append((finished - progress.started) / 1e9)
                                if len(samples) == 3:
                                    tqdm.write(f"  Last 3 runs: median {median(samples):.3f}s including confirmation")
                        else:
                            tqdm.write(f"{client}: cached build matches. No transfer needed.")
                        if not active:
                            tqdm.write("Waiting for next request...")
                    elif op:
                        progress.record(client, op, pos, total, clock())
                    ready = clock()
        finally:
            for _, progress in active.values():
                progress.close()


if __name__ == "__main__":
    if sys.argv[1] == "header":
        header(read_key(Path(sys.argv[2])))
    elif sys.argv[1] == "provision":
        provision(*map(Path, sys.argv[2:]))
