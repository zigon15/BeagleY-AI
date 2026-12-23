#!/usr/bin/python3 -I
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1", "tqdm==4.67.1"]
# ///

import argparse
import fcntl
import hashlib
import json
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO

ROOT = Path(__file__).resolve().parent
NETBOOT = ROOT / "build/netboot/sd/sd.img"
SECTOR = 512
MIB = 1024 * 1024
CHUNK_SIZE = 4 * MIB
PROJECT_TAG = b"BYAI-p06"
PROJECT_OFFSET = 352  # standalone MBR boot-code area; never copied to the paired card
PROJECT_NUMBERS = (1, 2, 4)
PARTITION = struct.Struct("<IBBH")  # sectors (0 = remainder), MBR type, preserve, reserved


def project_ranges(spec: bytes, first: int, blocks: int):
    """Resolve a compact layout without accepting absolute addresses."""
    if len(spec) != 24 or not 0 < first < blocks <= 0xffffffff:
        raise ValueError("Invalid project layout or card capacity")
    ranges = []
    cursor = first
    for number, (size, kind, keep, reserved) in zip(PROJECT_NUMBERS, PARTITION.iter_unpack(spec)):
        if reserved or keep > 1 or (number == 1 and (keep or kind != 12)):
            raise ValueError("Invalid P1 or partition policy")
        if not kind:
            if size or keep:
                raise ValueError("Unused partition must be empty")
            ranges.append((0, 0, 0))
            continue
        size = size or blocks - cursor
        if (kind not in (12, 0x83, 0xda) or size <= 0 or cursor + size > blocks or
                (kind == 12 and size < 64 * 2048)):
            raise ValueError(f"Invalid or oversized project partition P{number}")
        ranges.append((kind, cursor, size))
        cursor += size
    return ranges


def project_template(mbr: bytes, length: int):
    if mbr[PROJECT_OFFSET:PROJECT_OFFSET+8] != PROJECT_TAG:
        return None
    if (length % SECTOR or len(mbr) != SECTOR or mbr[510:] != b"\x55\xaa" or any(mbr[478:494])):
        raise ValueError("Invalid standalone project MBR")
    spec = mbr[360:384]
    sizes = struct.unpack_from("<3Q", mbr, 384)
    ranges = project_ranges(spec, 2048, length // SECTOR)
    for n, (kind, start, blocks), size in zip(PROJECT_NUMBERS, ranges, sizes):
        actual = struct.unpack_from("<B3xB3xII", mbr, 446+16*(n-1))
        if (actual != (128 if n == 1 else 0, kind, start, blocks) or
                bool(kind) != bool(size) or size % SECTOR or size > blocks * SECTOR):
            raise ValueError(f"Project layout and image disagree at P{n}")
    return spec, ranges, sizes


def check_ext4(sb, size: int) -> None:
    if len(sb) != 1024 or sb[56:58] != b"\x53\xef":
        raise ValueError("Missing ext4 superblock")
    blocks, = struct.unpack_from("<I", sb, 4)
    log_block, = struct.unpack_from("<I", sb, 24)
    features, = struct.unpack_from("<I", sb, 96)
    if features & 0x80:  # EXT4_FEATURE_INCOMPAT_64BIT
        blocks |= struct.unpack_from("<I", sb, 336)[0] << 32
    if not blocks or log_block > 6 or blocks * (1024 << log_block) > size:
        raise ValueError("Invalid ext4 filesystem size")


def check_fat32(seed, size: int):
    """Check the BPB against the number of bytes supplied in the seed."""
    if len(seed) < SECTOR or seed[510:512] != b"\x55\xaa" or seed[82:90] != b"FAT32   ":
        raise ValueError("Invalid FAT32 seed")
    bps, cluster, reserved, copies = struct.unpack_from("<HBHB", seed, 11)
    total, fat = struct.unpack_from("<II", seed, 32)
    fsinfo, backup = struct.unpack_from("<HH", seed, 48)
    data_start = reserved + copies * fat
    if (bps != SECTOR or not cluster or cluster & (cluster-1) or cluster > 128 or
            copies != 2 or not fat or not 0 < fsinfo < backup or backup + fsinfo >= reserved or
            size % SECTOR or not data_start < size//SECTOR <= total or
            not 65525 <= (total-data_start)//cluster <= min(0x0fffffef, fat*128-2)):
        raise ValueError("Unsupported FAT32 seed geometry")
    return cluster, reserved, copies, total, fat, fsinfo, backup


def check_volume(header, kind, start, blocks, size):
    """Validate a volume before flashing or signing its deployment manifest."""
    if kind == 12:
        check_fat32(header,size)
        hidden, total = struct.unpack_from("<II", header, 28)
        if hidden != start or (blocks and total != blocks):
            raise ValueError("FAT32 partition and BPB disagree")
    elif kind == 0x83:
        check_ext4(header[1024:2048],size)


def check_volumes(source, ranges, sizes):
    for (kind, start, blocks), size in zip(ranges, sizes):
        if kind in (12, 0x83):
            source.seek(start*SECTOR)
            check_volume(source.read(2048),kind,start,blocks,size)


def grow_fat32(seed, start: int, sectors: int) -> bytes:
    """Expand a fresh contiguous FAT32 seed, retaining cluster numbers.

    Only the FATs grow. The data area moves as a unit, so directory and
    file chains (including subdirectories) stay valid. No card reads or
    filesystem tools are needed in the privileged flasher.
    """
    cluster, reserved, copies, old_total, old_fat, fsinfo, backup = check_fat32(seed, len(seed))
    data_start = reserved + copies * old_fat
    if old_total > sectors:
        raise ValueError("Unsupported FAT32 seed geometry")
    # Round up to whole sectors, including reserved entries 0 and 1.
    unit = 128*cluster+copies
    fat = max(old_fat, (sectors-reserved+2*cluster+unit-1)//unit)
    clusters = (sectors-reserved-copies*fat)//cluster
    old_clusters = (old_total-data_start)//cluster
    if not old_clusters <= clusters < 0x0ffffff0:
        raise ValueError("Card capacity incompatible with FAT32 cluster size")
    header = bytearray(seed[:reserved*SECTOR])
    # Retain the freshly formatted seed's allocation count. FreeRTOS+FAT
    # would otherwise scan the entire enlarged FAT on the first model load.
    info = bytearray(seed[fsinfo*SECTOR:(fsinfo+1)*SECTOR])
    free, = struct.unpack_from("<I", info, 488)
    if free <= old_clusters:
        struct.pack_into("<I", info, 488, free + clusters - old_clusters)
    for offset in (0, backup*SECTOR):
        struct.pack_into("<III", header, offset+28, start, sectors, fat)
        pos = offset + fsinfo*SECTOR
        header[pos:pos+SECTOR] = info
    for i in range(copies):
        pos = (reserved + i*old_fat)*SECTOR
        header.extend(seed[pos:pos+old_fat*SECTOR])
        header.extend(bytes((fat-old_fat)*SECTOR))
    header.extend(seed[data_start*SECTOR:])
    return bytes(header)


def prepare_custom(source: BinaryIO, capacity: int, template):
    """Validate the complete template and size the last volume before writing."""
    spec, old, sizes = template
    if capacity % SECTOR or os.fstat(source.fileno()).st_size > capacity:
        raise RuntimeError("Card cannot hold project template")
    new = project_ranges(spec, 2048, capacity//SECTOR)
    source.seek(0)
    digest = hashlib.file_digest(source, "sha256").hexdigest()
    lines = Path(source.name).with_name("build-info.txt").read_text().splitlines()
    if [line for line in lines if line.endswith("  sd.img")] != [f"{digest}  sd.img"]:
        raise RuntimeError("Invalid project image checksum")
    mbr = bytearray(read_sector(source, 0))
    end = os.fstat(source.fileno()).st_size
    volume = b""
    check_volumes(source,old,sizes)
    for n, (kind, start, blocks), (_, _, previous), size in zip(PROJECT_NUMBERS, new, old, sizes):
        if blocks == previous:
            continue
        offset = 446+16*(n-1)
        struct.pack_into("<I", mbr, offset+12, blocks)
        mbr[offset+5:offset+8] = chs(start+blocks-1)
        if kind == 12:
            source.seek(start*SECTOR)
            end = start*SECTOR
            volume = grow_fat32(source.read(size), start, blocks)
            struct.pack_into("<Q",mbr,384+PROJECT_NUMBERS.index(n)*8,len(volume))
    return mbr, end, volume


def write_custom(source: BinaryIO, target: BinaryIO, plan) -> None:
    """Copy the fixed region and any resized FAT, then publish the MBR."""
    mbr, end, volume = plan
    source.seek(SECTOR)
    target.seek(SECTOR)
    copy_bytes(source, target, end-SECTOR)
    for pos in range(0, len(volume), CHUNK_SIZE):
        chunk = memoryview(volume)[pos:pos+CHUNK_SIZE]
        if target.write(chunk) != len(chunk):
            raise OSError("Incomplete FAT32 data write.")
    target.seek(0)
    if target.write(mbr) != SECTOR:
        raise OSError("Incomplete partition table write.")


@dataclass(frozen=True)
class Card:
    path: str
    size: int
    model: str
    sequence: int

    @property
    def label(self) -> str:
        return f"{self.path} — {self.size / 1e9:.2f} GB — {self.model}"


def available_cards(image_size: int) -> list[Card]:
    columns = "PATH,KNAME,TYPE,SIZE,MODEL,RM,RO,TRAN,MOUNTPOINTS"
    devices = json.loads(subprocess.check_output(
        ["lsblk", "--json", "--bytes", "--tree", "--output", columns]
    ))["blockdevices"]
    cards = []
    for disk in devices:
        if disk["type"] != "disk" or disk["ro"] or disk["size"] < image_size:
            continue
        parts = disk.get("children", [])
        if any(part["type"] != "part" or part.get("children") for part in parts):
            continue  # Active RAID, encrypted volumes, LVM, etc.
        if any(any(node["mountpoints"]) for node in [disk, *parts]):
            continue  # Includes swap and the disk hosting the running system.
        sysfs = Path("/sys/class/block") / disk["kname"]
        media_type = sysfs / "device/type"
        native_sd = disk["kname"].startswith("mmcblk") and media_type.is_file()
        if not (disk["tran"] == "usb" and disk["rm"]) and not (
            native_sd and media_type.read_text().strip() == "SD"
        ):
            continue
        sequence = int((sysfs / "diskseq").read_text())
        cards.append(Card(disk["path"], disk["size"], disk["model"] or "SD card", sequence))
    return cards


def chs(lba: int) -> bytes:
    """DOS compatibility fields for the 255-head, 63-sector sfdisk geometry."""
    cylinder, track = divmod(lba, 255 * 63)
    if cylinder > 1023:
        return b"\xfe\xff\xff"
    head, sector = divmod(track, 63)
    return bytes((head, (sector + 1) | ((cylinder >> 8) << 6), cylinder & 255))


def copy_bytes(source: BinaryIO, target: BinaryIO, remaining: int) -> None:
    while remaining:
        chunk = source.read(min(remaining, CHUNK_SIZE))
        if not chunk:
            raise RuntimeError("Truncated SD image.")
        if target.write(chunk) != len(chunk):
            raise OSError("Incomplete SD write.")
        remaining -= len(chunk)


class IncompatibleCard(RuntimeError):
    """The card cannot safely receive a Boot Manager-only update."""


def read_sector(disk: BinaryIO, lba: int) -> bytes:
    disk.seek(lba * SECTOR)
    data = disk.read(SECTOR)
    if len(data) != SECTOR:
        raise RuntimeError(f"Short read at sector {lba}.")
    return data


@dataclass(frozen=True)
class NetbootLayout:
    disk_id: int
    meta0: int
    meta1: int
    tispl: int
    uboot: int
    raw: int
    local: int
    p3: int
    p1: int
    p2: int
    end: int

    @classmethod
    def load(cls) -> "NetbootLayout":
        # The privileged flasher runs in isolated mode. Read data only.
        config = (ROOT / "projects/netboot/layout.env").read_text()
        fields = ("DISK_ID", "META0", "META1", "TISPL_LBA", "UBOOT_LBA", "RAW_LBA",
                  "LOCAL_LBA", "FAT_LBA", "PROJECT_LBA", "ROOT_LBA", "END_LBA")
        try:
            values = dict(line.split("=", 1) for line in config.splitlines() if line and not line.startswith("#"))
            layout = cls(*(int(values[key], 0) for key in fields))
        except (KeyError, ValueError) as error:
            raise RuntimeError("Invalid netboot layout.env.") from error
        if not (0 < layout.meta0 < layout.meta1 < layout.tispl < layout.uboot < layout.raw
                < layout.local < layout.p3 < layout.p1 < layout.p2 < layout.end <= 0xffffffff):
            raise RuntimeError("Invalid netboot region boundaries.")
        return layout

    @property
    def updater_bytes(self) -> int:
        return (self.p1 - self.p3) * SECTOR

    def blocks(self, capacity: int) -> int:
        blocks, remainder = divmod(capacity, SECTOR)
        if remainder or not self.end <= blocks <= 0xffffffff:
            raise RuntimeError("Unsupported netboot card capacity for 512-byte sectors and 32-bit LBAs.")
        return blocks

    def check_partitions(self, disk: BinaryIO, blocks: int, *, template=False) -> bytes:
        # The template ends at END_LBA; a flashed card has P2 expanded to its
        # actual capacity. Old layouts with P3 at the end share the disk ID.
        mbr = read_sector(disk, 0)
        entries = [struct.unpack_from("<B3xB3xII", mbr, 446 + i * 16) for i in range(4)]
        if (mbr[510:] != b"\x55\xaa" or struct.unpack_from("<I", mbr, 440)[0] != self.disk_id or
                entries[2] != (0x80, 0x0e, self.p3, self.p1 - self.p3)):
            raise IncompatibleCard("Unexpected netboot partition table.")
        cursor = self.p1
        for n in PROJECT_NUMBERS:
            flag, kind, start, size = entries[n-1]
            if n != 1 and not any(mbr[446+16*(n-1):446+16*n]):
                continue
            if (flag or kind not in (12, 0x83, 0xda) or (n == 1 and kind != 12)
                    or not size or start != cursor or start + size > blocks):
                raise IncompatibleCard("Invalid project partitions.")
            cursor += size
        if template and (entries[:2] != [(0, 12, self.p1, self.p2-self.p1),
                                       (0, 0x83, self.p2, blocks-self.p2)] or any(mbr[494:510])):
            raise IncompatibleCard("Unexpected template geometry.")
        bpb = read_sector(disk, self.p3)
        if (bpb[510:] != b"\x55\xaa" or bpb[43:62] != b"NETBOOT    FAT16   " or
                struct.unpack_from("<H", bpb, 11)[0] != SECTOR or
                struct.unpack_from("<II", bpb, 28) != (self.p3, self.p1 - self.p3)):
            raise IncompatibleCard("Unexpected netboot updater FAT16 boot sector.")
        return mbr

    def installed_project(self, disk: BinaryIO, capacity: int) -> str:
        """Match the Boot Manager's checks for legacy and custom journals."""
        blocks = self.blocks(capacity)
        self.check_partitions(disk, blocks)
        limits = (self.local - self.raw, self.uboot - self.tispl, self.raw - self.uboot,
                  self.p2 - self.p1, blocks - self.p2)
        newest = None
        for lba in (self.meta0, self.meta1):
            record = read_sector(disk, lba)
            magic, generation, state = struct.unpack_from("<8sII", record)
            custom = magic == b"BYAI-r06"
            manifest = record[16:360 if custom else 296]
            version, name, disk_id, reserved = struct.unpack_from("<8s32sII", manifest)
            bounds = limits
            if custom:
                try:
                    ranges = project_ranges(manifest[288:312], self.p1, blocks)
                except ValueError:
                    continue
                bounds = (*limits[:3], *(size for _, _, size in ranges))
            sizes = [struct.unpack_from("<Q", manifest, 48 + 40 * i)[0] for i in range(len(bounds))]
            if (magic not in (b"BYAI-r04", b"BYAI-r06") or state > 1 or
                    version != (b"BYAI-v06" if custom else b"BYAI-v04") or
                    disk_id != self.disk_id or reserved or not re.fullmatch(rb"[\w.-]{1,31}\0+", name) or
                    hashlib.sha256(record[:480]).digest() != record[480:] or
                    hashlib.sha256(manifest[:-32]).digest() != manifest[-32:] or
                    sizes[0] < SECTOR or any(n > limit * SECTOR for n, limit in zip(sizes, bounds)) or
                    (custom and any(bool(n) != bool(limit) or n % SECTOR
                                    for n, limit in zip(sizes[3:], bounds[3:])))):
                continue
            if newest is not None and generation == newest[0] and record != newest[1]:
                raise IncompatibleCard("Conflicting netboot installation records.")
            if newest is None or generation > newest[0]:
                project = name.rstrip(b"\0").decode("ascii")
                newest = generation, record, project if state else f"none (interrupted installation of {project})"
        if newest is None:
            raise IncompatibleCard("No valid netboot installation record.")
        return newest[2]


def check_template(source: BinaryIO, layout: NetbootLayout) -> bytes:
    info = Path(source.name).with_name("build-info.txt").read_text().splitlines()
    source.seek(0)
    if ("Netboot sizing: P2 at card end" not in info or "Netboot protocol: 4" not in info or
            os.fstat(source.fileno()).st_size != layout.end * SECTOR or
            hashlib.file_digest(source, "sha256").hexdigest() + "  sd.img" not in info):
        raise RuntimeError("Rebuild the netboot template with ./projects/netboot/build.py sd.")
    return layout.check_partitions(source, layout.end, template=True)


def write_netboot(source: BinaryIO, target: BinaryIO, capacity: int, *, log=print) -> None:
    """Full provisioning: expand the last physical partition without moving any data."""
    layout = NetbootLayout.load()
    blocks = layout.blocks(capacity)
    mbr = bytearray(check_template(source, layout))

    # Only P2's length and corresponding end CHS vary with card capacity.
    struct.pack_into("<I", mbr, 462 + 12, blocks - layout.p2)
    mbr[462 + 5:462 + 8] = chs(blocks - 1)
    log(f"Netboot: P3 updater LBA {layout.p3}, P1 project LBA {layout.p1}, "
        f"P2 project storage {(blocks - layout.p2) / 2048:.1f} MiB.")

    # Stream the whole template body unchanged; publish the partition table last.
    source.seek(SECTOR)
    target.seek(SECTOR)
    copy_bytes(source, target, (layout.end - 1) * SECTOR)
    target.seek(0)
    if target.write(mbr) != SECTOR:
        raise OSError("Incomplete partition table write.")


def write_project_data(source: BinaryIO, target: BinaryIO, capacity: int) -> None:
    """Expand a standalone RTOS raw P2 without padding the deployment image."""
    size = os.fstat(source.fileno()).st_size
    blocks = capacity // SECTOR
    mbr = bytearray(read_sector(source, 0))
    active, kind, boot, length = struct.unpack_from("<B3xB3xII", mbr, 446)
    flag, data_type, start, count = struct.unpack_from("<B3xB3xII", mbr, 462)
    if (capacity < size or capacity % SECTOR or blocks > 0xffffffff or
            mbr[510:] != b"\x55\xaa" or any(mbr[478:510]) or active != 0x80 or
            kind not in (4, 6, 14, 11, 12) or not boot or not length or boot + length > start or
            flag or data_type != 0xda or not count or (start + count)*SECTOR != size):
        raise RuntimeError("Invalid RTOS project data partition or card capacity")
    source.seek(0)
    expected = hashlib.file_digest(source, "sha256").hexdigest() + "  sd.img"
    info = Path(source.name).with_name("build-info.txt").read_text().splitlines()
    if [line for line in info if line.endswith("  sd.img")] != [expected]:
        raise RuntimeError("Invalid RTOS project image checksum")
    struct.pack_into("<I", mbr, 474, blocks-start)
    mbr[467:470] = chs(blocks-1)
    source.seek(SECTOR)
    target.seek(SECTOR)
    copy_bytes(source, target, size-SECTOR)
    target.seek(0)
    if target.write(mbr) != SECTOR:
        raise OSError("Incomplete partition table write.")


def region_digest(disk: BinaryIO, offset: int, size: int) -> bytes:
    disk.seek(offset)
    digest = hashlib.sha256()
    while size:
        chunk = disk.read(min(size, CHUNK_SIZE))
        if not chunk:
            raise RuntimeError("Truncated Boot Manager partition.")
        digest.update(chunk)
        size -= len(chunk)
    return digest.digest()


def write_image(source: BinaryIO, target: BinaryIO, card: Card, *, netboot: bool,
                update_only: bool = False) -> int:
    from tqdm import tqdm

    size = os.fstat(source.fileno()).st_size
    info = Path(source.name).with_name("build-info.txt")
    project_data = (not netboot and info.is_file() and
                    "Netboot payload: RTOS data.img" in info.read_text().splitlines())
    plan = None
    if not netboot:
        template = project_template(read_sector(source, 0), size)
        source.seek(0)
        if template:
            plan = prepare_custom(source, card.size, template)
            size = plan[1] + len(plan[2])
    if update_only:
        if not netboot:
            raise RuntimeError("Only netboot supports Boot Manager updates.")
        layout = NetbootLayout.load()
        check_template(source, layout)
        # Recheck under the exclusive open immediately before writing. Never
        # fall back to a full flash if the card or its metadata changed.
        layout.installed_project(target, card.size)
        offset = layout.p3 * SECTOR
        size = layout.updater_bytes
        expected = region_digest(source, offset, size)
        source.seek(offset)
        target.seek(offset)
    # Count only the bytes that will actually be written.
    with tqdm.wrapattr(
        target, "write", total=size, bytes=False, desc=f"Writing {card.path}",
        unit="MiB", unit_scale=1 / MIB, dynamic_ncols=True, miniters=CHUNK_SIZE,
        bar_format="{l_bar}{bar}| {n:.1f}/{total:.1f} MiB [{elapsed}<{remaining}, {rate_fmt}]",
    ) as out:
        if netboot and not update_only:
            write_netboot(source, out, card.size, log=tqdm.write)
        elif plan:
            write_custom(source, out, plan)
        elif project_data:
            write_project_data(source, out, card.size)
        else:
            copy_bytes(source, out, size)
    print("Synchronizing SD card...", flush=True)
    target.flush()
    os.fsync(target.fileno())
    if update_only:
        print("Verifying Boot Manager partition (SHA-256)...", flush=True)
        os.posix_fadvise(target.fileno(), offset, size, os.POSIX_FADV_DONTNEED)
        if region_digest(target, offset, size) != expected:
            raise RuntimeError("Boot Manager readback failed. P3 may be incomplete.")
        print("P3 verified. Project partitions and installation records preserved.")
    return size


def choose_netboot_action(target: BinaryIO, card: Card) -> str:
    import questionary

    layout = NetbootLayout.load()
    try:
        project = layout.installed_project(target, card.size)
    except IncompatibleCard as error:
        print(f"Boot Manager-only update unavailable: {error}")
    else:
        print(f"Existing netboot card: {card.label}\nInstalled project: {project}")
        action = questionary.select("Which operation?", choices=[
            questionary.Choice(f"Update Boot Manager only (P3, {layout.updater_bytes // MIB} MiB; "
                               "preserve installed project)", value="update"),
            questionary.Choice("Full reflash (erase installed project)", value="full"),
            questionary.Choice("Cancel", value="cancel"),
        ]).unsafe_ask()
        if action != "full":
            return action
    if questionary.confirm(f"Erase {card.label} and write the full netboot image?", default=False).unsafe_ask():
        return "full"
    return "cancel"


def check_device(fd: int, card: Card, netboot: bool) -> None:
    if not stat.S_ISBLK(os.fstat(fd).st_mode):
        raise RuntimeError("Target is not a block device.")
    # Linux BLKGETDISKSEQ identifies this insertion, even if /dev/sdX was reused.
    sequence, = struct.unpack("=Q", fcntl.ioctl(fd, 0x80081280, bytes(8)))
    if sequence != card.sequence:
        raise RuntimeError("The selected card was replaced.")
    if netboot:
        sector_size, = struct.unpack("=I", fcntl.ioctl(fd, 0x1268, bytes(4)))  # BLKSSZGET
        capacity, = struct.unpack("=Q", fcntl.ioctl(fd, 0x80081272, bytes(8)))  # BLKGETSIZE64
        if sector_size != SECTOR or capacity != card.size:
            raise RuntimeError("Netboot requires a 512-byte sector card with the selected capacity.")


def flash(image: Path, card: Card) -> None:
    with image.open("rb") as source:
        size = os.fstat(source.fileno()).st_size
        if card not in available_cards(size):
            raise RuntimeError("The selected card changed or is no longer available.")
        # Exclusive open fails if the kernel has mounted/claimed the card meanwhile.
        netboot = image == NETBOOT
        access = os.O_RDWR if netboot else os.O_WRONLY
        fd = os.open(card.path, access | os.O_EXCL | os.O_NOFOLLOW)
        with os.fdopen(fd, "r+b" if netboot else "wb") as target:
            check_device(fd, card, netboot)
            update_only = False
            if netboot:
                action = choose_netboot_action(target, card)
                if action not in ("update", "full"):
                    return
                update_only = action == "update"
                check_device(fd, card, netboot)
            started = time.monotonic()
            size = write_image(source, target, card, netboot=netboot, update_only=update_only)
    print(f"Flash complete: {size / MIB:.1f} MiB in {time.monotonic() - started:.1f}s.")


def available_images() -> dict[str, Path]:
    images = {}
    for project in sorted((ROOT / "projects").iterdir()):
        if project.is_dir():
            directory = ROOT / "build" / project.name
            for image in (directory / "sd/sd.img", directory / "sd.img"):
                if image.is_file():
                    images[project.name] = image
                    break
    return images


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Flash a built SD image to a removable card.",
        epilog="Select netboot on an existing v4 card to update only the Boot Manager (P3) "
               "and preserve the installed project.",
    )
    parser.add_argument("--phase1", choices=("p3", "p1", "empty", "damaged"),
                        help="use a Phase 1 ROM partition probe instead of a project image")
    args = parser.parse_args()
    try:
        import questionary
        import tqdm
    except ModuleNotFoundError as error:
        if error.name not in ("questionary", "tqdm"):
            raise
        # Never run uv or import user-site packages as root.
        if os.geteuid() != 0 and shutil.which("uv"):
            os.execvp("uv", ["uv", "run", "--script", __file__, *sys.argv[1:]])
        sys.exit("Install Questionary and tqdm for the system Python: ./install-prerequisites.sh")

    if args.phase1:
        project = f"Phase 1 ROM probe ({args.phase1})"
        filename = "sd.img" if args.phase1 == "p3" else f"{args.phase1}.img"
        image = ROOT / "build/netboot/phase1/sd" / filename
        if not image.is_file():
            sys.exit("Build the ROM probes first: ./projects/netboot/build.py phase1")
    else:
        images = available_images()
        if not images:
            sys.exit("No built images. Run the project's build.py sd first.")
        project = questionary.select("Which SD image should be flashed?", choices=list(images)).unsafe_ask()
        image = images[project]
    cards = available_cards(image.stat().st_size)
    if not cards:
        sys.exit("No writable, unmounted SD card large enough for this image was found.")
    card = questionary.select("Which SD device?", choices=[
        questionary.Choice(c.label, value=c) for c in cards
    ]).unsafe_ask()
    if image == NETBOOT or questionary.confirm(f"Erase {card.label} and write {project}?", default=False).unsafe_ask():
        flash(image, card)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except PermissionError as error:
        if os.geteuid() == 0:
            sys.exit(str(error))
        sys.exit("Write access to the SD device is required. Run sudo ./flash.py.")
    except (OSError, EOFError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
