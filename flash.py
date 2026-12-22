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

    def check_partitions(self, disk: BinaryIO, blocks: int) -> bytes:
        # The template ends at END_LBA; a flashed card has P2 expanded to its
        # actual capacity. Old layouts with P3 at the end share the disk ID.
        mbr = read_sector(disk, 0)
        entries = [struct.unpack_from("<B3xB3xII", mbr, 446 + i * 16) for i in range(3)]
        if (mbr[510:] != b"\x55\xaa" or struct.unpack_from("<I", mbr, 440)[0] != self.disk_id or
                mbr[494:510] != bytes(16) or entries != [
                    (0, 0x0c, self.p1, self.p2 - self.p1),
                    (0, 0x83, self.p2, blocks - self.p2),
                    (0x80, 0x0e, self.p3, self.p1 - self.p3)]):
            raise IncompatibleCard("Unexpected netboot partition table.")
        bpb = read_sector(disk, self.p3)
        if (bpb[510:] != b"\x55\xaa" or bpb[43:62] != b"NETBOOT    FAT16   " or
                struct.unpack_from("<H", bpb, 11)[0] != SECTOR or
                struct.unpack_from("<II", bpb, 28) != (self.p3, self.p1 - self.p3)):
            raise IncompatibleCard("Unexpected netboot updater FAT16 boot sector.")
        return mbr

    def installed_project(self, disk: BinaryIO, capacity: int) -> str:
        """Match the Boot Manager's checks for the newest valid v4 journal record."""
        blocks = self.blocks(capacity)
        self.check_partitions(disk, blocks)
        limits = (self.local - self.raw, self.uboot - self.tispl, self.raw - self.uboot,
                  self.p2 - self.p1, blocks - self.p2)
        newest = None
        for lba in (self.meta0, self.meta1):
            record = read_sector(disk, lba)
            magic, generation, state = struct.unpack_from("<8sII", record)
            manifest = record[16:296]
            version, name, disk_id, reserved = struct.unpack_from("<8s32sII", manifest)
            sizes = [struct.unpack_from("<Q", manifest, 48 + 40 * i)[0] for i in range(5)]
            if (magic != b"BYAI-r04" or state > 1 or version != b"BYAI-v04" or
                    disk_id != self.disk_id or reserved or not re.fullmatch(rb"[\w.-]{1,31}\0+", name) or
                    hashlib.sha256(record[:480]).digest() != record[480:] or
                    hashlib.sha256(manifest[:248]).digest() != manifest[248:] or
                    sizes[0] < SECTOR or any(n > limit * SECTOR for n, limit in zip(sizes, limits))):
                continue
            if newest is not None and generation == newest[0] and record != newest[1]:
                raise IncompatibleCard("Conflicting netboot installation records.")
            if newest is None or generation > newest[0]:
                project = name.rstrip(b"\0").decode("ascii")
                newest = generation, record, project if state else f"none (interrupted installation of {project})"
        if newest is None:
            raise IncompatibleCard("No valid netboot v4 installation record.")
        return newest[2]


def check_template(source: BinaryIO, layout: NetbootLayout) -> bytes:
    info = Path(source.name).with_name("build-info.txt").read_text().splitlines()
    source.seek(0)
    if ("Netboot sizing: P2 at card end" not in info or "Netboot protocol: 4" not in info or
            os.fstat(source.fileno()).st_size != layout.end * SECTOR or
            hashlib.file_digest(source, "sha256").hexdigest() + "  sd.img" not in info):
        raise RuntimeError("Rebuild the netboot template with ./projects/netboot/build.py sd.")
    return layout.check_partitions(source, layout.end)


def write_netboot(source: BinaryIO, target: BinaryIO, capacity: int, *, log=print) -> None:
    """Full provisioning: expand the last physical partition without moving any data."""
    layout = NetbootLayout.load()
    blocks = layout.blocks(capacity)
    mbr = bytearray(check_template(source, layout))

    # Only P2's length and corresponding end CHS vary with card capacity.
    struct.pack_into("<I", mbr, 462 + 12, blocks - layout.p2)
    mbr[462 + 5:462 + 8] = chs(blocks - 1)
    log(f"Netboot: P3 updater LBA {layout.p3}, P1 project LBA {layout.p1}, "
        f"P2 rootfs {(blocks - layout.p2) / 2048:.1f} MiB.")

    # Stream the whole template body unchanged; publish the partition table last.
    source.seek(SECTOR)
    target.seek(SECTOR)
    copy_bytes(source, target, (layout.end - 1) * SECTOR)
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
        print(f"Existing netboot v4 card: {card.label}\nInstalled project: {project}")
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
    except (OSError, EOFError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
