#!/usr/bin/python3 -I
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

try:
    import questionary
except ModuleNotFoundError as error:
    if error.name != "questionary":
        raise
    questionary = None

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


def available_images() -> dict[str, Path]:
    images = {}
    for project in sorted((ROOT / "projects").iterdir()):
        if project.is_dir():
            directory = ROOT / "build" / project.name
            for image in (directory / "sd/sd.img", directory / "sd.img"):
                if image.is_file():
                    images[project.name] = image
                    break
    bootstrap = ROOT / "build/base-linux/netboot-sd/sd.img"
    if bootstrap.is_file():
        images["Ethernet boot (U-Boot only; Linux from host)"] = bootstrap
    return images


def select_label(prompt: str, labels: list[str]) -> str:
    if questionary is not None:
        return questionary.select(prompt, choices=labels).unsafe_ask()

    print(prompt)
    numbered = {str(index): label for index, label in enumerate(labels, start=1)}
    for number, label in numbered.items():
        print(f"  {number}. {label}")
    while True:
        number = input("Selection: ").strip()
        if number in numbered:
            return numbered[number]
        print(f"Enter a number from 1 to {len(labels)}.")


def confirm_erase(prompt: str) -> bool:
    if questionary is not None:
        return questionary.confirm(prompt, default=False).unsafe_ask()
    return input(f"{prompt} [y/N] ").strip().lower() in {"y", "yes"}


def main() -> None:
    images = available_images()
    if not images:
        sys.exit("No built images. Run the project's build.py sd or ./projects/base-linux/build.py netboot-sd.")
    project = select_label("Which SD image should be flashed?", list(images))
    image = images[project]
    cards = available_cards(image.stat().st_size)
    if not cards:
        sys.exit("No writable, unmounted SD card large enough for this image was found.")
    by_label = {card.label: card for card in cards}
    card = by_label[select_label("Which SD device?", list(by_label))]
    confirmation = f"Erase {card.label} and write {project}?"
    if confirm_erase(confirmation):
        flash(image, card)


if __name__ == "__main__":
    try:
        # Keep the usual Questionary UI for a user with uv. Under sudo the
        # system interpreter can run the entire flasher without user packages.
        if questionary is None and os.geteuid() != 0 and shutil.which("uv"):
            os.execvp("uv", ["uv", "run", "--script", __file__, *sys.argv[1:]])
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except PermissionError as error:
        if os.geteuid() == 0:
            sys.exit(str(error))
        sys.exit("Write access to the SD device is required. Run sudo ./flash.py.")
    except (OSError, EOFError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
