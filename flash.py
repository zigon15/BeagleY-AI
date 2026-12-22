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


def write_netboot(source: BinaryIO, target: BinaryIO, capacity: int, *, log=print) -> None:
    """Expand the last physical partition (MBR entry 2) without moving any data."""
    # The privileged flasher runs in Python isolated mode. Read layout data only.
    config = (ROOT / "projects/netboot/layout.env").read_text()
    layout = dict(line.split("=", 1) for line in config.splitlines() if line and not line.startswith("#"))
    p3, p1, p2, end, disk_id = (int(layout[key], 0) for key in
                                ("FAT_LBA", "PROJECT_LBA", "ROOT_LBA", "END_LBA", "DISK_ID"))
    blocks, remainder = divmod(capacity, SECTOR)
    if remainder or not end <= blocks <= 0xffffffff:
        raise RuntimeError("Unsupported netboot card capacity for 512-byte sectors and 32-bit LBAs.")
    p3_size = p1 - p3

    # Previous V2 templates put P3 after P2 and share the same disk ID.
    # Verify the sizing capability and the actual MBR before writing anything.
    info = Path(source.name).with_name("build-info.txt").read_text().splitlines()
    source.seek(0)
    if ("Netboot sizing: P2 at card end" not in info or "Netboot protocol: 4" not in info or
            os.fstat(source.fileno()).st_size != end * SECTOR or
            hashlib.file_digest(source, "sha256").hexdigest() + "  sd.img" not in info):
        raise RuntimeError("Rebuild the netboot template with ./projects/netboot/build.py sd.")
    source.seek(0)
    mbr = bytearray(source.read(SECTOR))
    entries = [struct.unpack_from("<B3xB3xII", mbr, 446 + i * 16) for i in range(4)]
    if (mbr[510:] != b"\x55\xaa" or struct.unpack_from("<I", mbr, 440)[0] != disk_id or
            entries != [(0, 0x0c, p1, p2 - p1), (0, 0x83, p2, end - p2),
                        (0x80, 0x0e, p3, p3_size), (0, 0, 0, 0)]):
        raise RuntimeError("Unexpected netboot template partition table.")
    source.seek(p3 * SECTOR)
    bpb = source.read(SECTOR)
    if (bpb[510:] != b"\x55\xaa" or bpb[43:62] != b"NETBOOT    FAT16   " or
            struct.unpack_from("<II", bpb, 28) != (p3, p3_size)):
        raise RuntimeError("Unexpected netboot updater FAT16 boot sector.")

    # Only P2's length and corresponding end CHS vary with card capacity.
    struct.pack_into("<I", mbr, 462 + 12, blocks - p2)
    mbr[462 + 5:462 + 8] = chs(blocks - 1)
    log(f"Netboot: P3 updater LBA {p3}, P1 project LBA {p1}, P2 rootfs {(blocks - p2) / 2048:.1f} MiB.")

    # Stream the whole template body unchanged; publish the partition table last.
    source.seek(SECTOR)
    target.seek(SECTOR)
    copy_bytes(source, target, (end - 1) * SECTOR)
    target.seek(0)
    if target.write(mbr) != SECTOR:
        raise OSError("Incomplete partition table write.")


def write_image(source: BinaryIO, target: BinaryIO, card: Card, *, netboot: bool) -> None:
    from tqdm import tqdm

    size = os.fstat(source.fileno()).st_size
    # Count template writes, not the checksum pass or unused capacity in P2.
    with tqdm.wrapattr(
        target, "write", total=size, bytes=False, desc=f"Writing {card.path}",
        unit="MiB", unit_scale=1 / MIB, dynamic_ncols=True, miniters=CHUNK_SIZE,
        bar_format="{l_bar}{bar}| {n:.1f}/{total:.1f} MiB [{elapsed}<{remaining}, {rate_fmt}]",
    ) as out:
        if netboot:
            write_netboot(source, out, card.size, log=tqdm.write)
        else:
            copy_bytes(source, out, size)
    print("Synchronizing SD card...", flush=True)
    target.flush()
    os.fsync(target.fileno())


def flash(image: Path, card: Card) -> None:
    with image.open("rb") as source:
        size = os.fstat(source.fileno()).st_size
        if card not in available_cards(size):
            raise RuntimeError("The selected card changed or is no longer available.")
        # Exclusive open fails if the kernel has mounted/claimed the card meanwhile.
        fd = os.open(card.path, os.O_WRONLY | os.O_EXCL | os.O_NOFOLLOW)
        with os.fdopen(fd, "wb") as target:
            if not stat.S_ISBLK(os.fstat(fd).st_mode):
                raise RuntimeError("Target is not a block device.")
            # Linux BLKGETDISKSEQ identifies this insertion, even if /dev/sdX was reused.
            sequence, = struct.unpack("=Q", fcntl.ioctl(fd, 0x80081280, bytes(8)))
            if sequence != card.sequence:
                raise RuntimeError("The selected card was replaced.")
            if image == NETBOOT:
                sector_size, = struct.unpack("=I", fcntl.ioctl(fd, 0x1268, bytes(4)))  # BLKSSZGET
                capacity, = struct.unpack("=Q", fcntl.ioctl(fd, 0x80081272, bytes(8)))  # BLKGETSIZE64
                if sector_size != SECTOR or capacity != card.size:
                    raise RuntimeError("Netboot requires a 512-byte sector card with the selected capacity.")
            started = time.monotonic()
            write_image(source, target, card, netboot=image == NETBOOT)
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
    parser = argparse.ArgumentParser(description="Flash a built SD image to a removable card.")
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
    confirmation = f"Erase {card.label} and write {project}?"
    if questionary.confirm(confirmation, default=False).unsafe_ask():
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
