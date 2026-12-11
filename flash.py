#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1"]
# ///

import fcntl
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

import questionary

ROOT = Path(__file__).resolve().parent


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


def flash(image: Path, card: Card) -> None:
    with image.open("rb") as source:
        if card not in available_cards(os.fstat(source.fileno()).st_size):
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
            print(f"Writing {image.name} to {card.path}...", flush=True)
            shutil.copyfileobj(source, target, length=4 * 1024 * 1024)
            target.flush()
            os.fsync(fd)
    print("Write complete.")


def main() -> None:
    images = [
        questionary.Choice(image.parent.name, value=image)
        for image in sorted((ROOT / "build").glob("*/sd.img"))
        if image.is_file() and (ROOT / "projects" / image.parent.name).is_dir()
    ]
    if not images:
        sys.exit("No built project images. Run the project's build.sh first.")
    image = questionary.select("Which project should be flashed?", images).unsafe_ask()
    cards = available_cards(image.stat().st_size)
    if not cards:
        sys.exit("No writable, unmounted SD card large enough for this image was found.")
    card = questionary.select(
        "Which SD device?", [questionary.Choice(c.label, value=c) for c in cards]
    ).unsafe_ask()
    confirmation = f"Erase {card.label} and write {image.parent.name}?"
    if questionary.confirm(confirmation, default=False).unsafe_ask():
        flash(image, card)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except PermissionError:
        sys.exit("Write access to the SD device is required. Run with permission to write that device.")
    except (OSError, EOFError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
