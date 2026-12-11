"""Install one example in a copy of the BeagleY-AI SD image without mounts or root."""

import json
import os
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


def debugfs(filesystem: str, command: str) -> bytes:
    result = subprocess.run(
        ["debugfs", "-w", "-R", command, filesystem], capture_output=True, check=True,
        env={**os.environ, "LC_ALL": "C"},
    )
    # debugfs reports command errors on stderr but often still exits with status 0.
    errors = [line for line in result.stderr.decode().splitlines() if not line.startswith("debugfs ")]
    if errors:
        raise RuntimeError(f"{command}: {'; '.join(errors)}")
    return result.stdout


def build_image(output: Path, payload: Path, destination: str) -> None:
    base = Path("build/base.img")
    table = json.loads(subprocess.check_output(["sfdisk", "--json", base]))["partitiontable"]
    rootfs, = [part for part in table["partitions"] if part["type"] == "83"]
    offset = rootfs["start"] * table["sectorsize"]
    end = offset + rootfs["size"] * table["sectorsize"]

    with TemporaryDirectory(dir=output.parent) as temp:
        image = Path(temp) / "sd.img"
        subprocess.run(["cp", "--reflink=auto", "--sparse=always", base, image], check=True)
        # The published image ends partway through the last sector of the root partition.
        size = image.stat().st_size
        if size < end:
            if end - size >= table["sectorsize"]:
                raise RuntimeError("Base image is missing complete root partition sectors.")
            with image.open("r+b") as disk:
                disk.truncate(end)
        filesystem = f"{image}?offset={offset}"
        debugfs(filesystem, f'write "{payload}" {destination}')
        mode = "0100755" if destination.startswith("/usr/bin/") else "0100644"
        debugfs(filesystem, f"set_inode_field {destination} mode {mode}")
        if debugfs(filesystem, f"cat {destination}") != payload.read_bytes():
            raise RuntimeError(f"Read-back mismatch for {destination}")
        image.replace(output)
    print(f"Built {output} with {destination}")


if __name__ == "__main__":
    output, payload, destination = sys.argv[1:]
    build_image(Path(output), Path(payload), destination)
