"""Build a standalone SD image from project-owned layout.json and staged volumes.

P1 is a bootable FAT32 directory. P2 and P4 accept a FAT32 directory, a
prepared ext4 image or a raw file. Sizes in the MBR describe the compact
template. Its boot-code area carries the requested sizes and policies so the
same verified image can be flashed directly or installed by the Boot Manager.
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
import flash

MIB = 1 << 20
TYPES = {"fat32": 12, "ext4": 0x83, "raw": 0xda}


def parse(config):
    if not isinstance(config, dict) or set(config) != {"partitions"} or not isinstance(config["partitions"], list):
        raise ValueError("Expected a partitions list")
    spec = bytearray(24)
    labels = {}
    for item in config["partitions"]:
        if not isinstance(item, dict) or set(item) - {"number", "filesystem", "label", "size_mib", "update"}:
            raise ValueError("Unsupported partition fields")
        n = item.get("number")
        if type(n) is not int or n not in flash.PROJECT_NUMBERS or n in labels:
            raise ValueError("Expected unique project partitions P1, P2, P4")
        filesystem = item.get("filesystem")
        kind = TYPES.get(filesystem) if isinstance(filesystem, str) else None
        size = item.get("size_mib")
        policy = item.get("update", "replace")
        if not kind or policy not in ("replace", "preserve"):
            raise ValueError(f"Invalid P{n} filesystem or update policy")
        if size != "remaining" and (type(size) is not int or not 1 <= size <= 0xffffffff//2048):
            raise ValueError(f"Invalid P{n} size_mib")
        label = item.get("label", f"PROJECT{n}")
        if not isinstance(label, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,11}", label):
            raise ValueError(f"Invalid P{n} label")
        labels[n] = label
        flash.PARTITION.pack_into(spec, flash.PROJECT_NUMBERS.index(n)*8,
                                  0 if size == "remaining" else size*2048, kind, policy == "preserve", 0)
    flash.project_ranges(spec, flash.NetbootLayout.load().p1, 0xffffffff)
    return bytes(spec), labels


def format_fat(path, folder, sectors, start, disk_id, label, expandable):
    if not folder.is_dir():
        raise ValueError(f"Expected FAT directory: {folder}")
    path.write_bytes(bytes(512))
    env = dict(os.environ, TZ="UTC", LC_ALL="C", SOURCE_DATE_EPOCH="946684800")
    args = ["-c", "8"] if expandable else []
    subprocess.run(["mformat", "-i", path, "-F", *args, "-T", str(sectors), "-H", str(start),
                    "-N", hex(disk_id), "-v", label, "::"], env=env, check=True)
    # Keep the ROM loader first and use a stable allocation order.
    for child in sorted(folder.iterdir(), key=lambda f: (f.name != "tiboot3.bin", f.name)):
        subprocess.run(["mcopy", "-s", "-i", path, child, "::"], env=env, check=True)


def pack(config, output, disk_id, sources, root_mib=None):
    spec, labels = parse(config)
    if set(labels) != set(sources):
        raise ValueError("Layout and supplied partition contents disagree")
    mbr = bytearray(512)
    mbr[352:360] = flash.PROJECT_TAG
    mbr[360:384] = spec
    mbr[510:] = b"\x55\xaa"
    struct.pack_into("<I", mbr, 440, disk_id)
    cursor = 2048
    with output.open("w+b") as disk:
        for i, (fixed, kind, _, _) in enumerate(flash.PARTITION.iter_unpack(spec)):
            if not kind:
                continue
            n = flash.PROJECT_NUMBERS[i]
            src = sources[n]
            make_root = kind == 0x83 and src.is_dir()
            if kind == 12:
                # 4 KiB clusters permit growth to large cards without a
                # giant FAT. Leave room for the FAT32 minimum cluster count.
                used = sum(p.stat().st_size+4096 for p in src.rglob("*"))
                blocks = fixed or max(264, (used//MIB)+16)*2048
                path = output.parent/f"p{n}.tmp"
                format_fat(path, src, blocks, cursor, disk_id+n, labels[n], not fixed)
            elif make_root:
                if n != 2 or not root_mib or root_mib < 1:
                    raise ValueError("An ext4 staging tree requires --root-mib for P2")
                blocks = fixed or root_mib*2048
                if blocks < root_mib*2048:
                    raise ValueError("P2 too small for prepared rootfs")
            else:
                path = src
                blocks = fixed or max(1,(path.stat().st_size+MIB-1)//MIB)*2048
                if kind == 0x83:
                    with src.open("rb") as root:
                        root.seek(1024)
                        flash.check_ext4(root.read(1024),src.stat().st_size)
            size = blocks*512 if make_root else (path.stat().st_size+511)//512*512
            if not size or size > blocks*512 or cursor+blocks > 0xffffffff:
                raise ValueError(f"Invalid P{n} payload size")
            struct.pack_into("<Q", mbr, 384+i*8, size)
            struct.pack_into("<B3sB3sII", mbr, 446+(n-1)*16, 128 if n == 1 else 0,
                             flash.chs(cursor), kind, flash.chs(cursor+blocks-1), cursor, blocks)
            if make_root:
                disk.truncate((cursor+blocks)*512)
                disk.flush()
                uuid = f"{disk_id:08x}-0000-4000-8000-000000000002"
                env = dict(os.environ, E2FSPROGS_FAKE_TIME=os.environ["SOURCE_DATE_EPOCH"])
                options = f"offset={cursor*512},hash_seed={uuid},lazy_itable_init=0,lazy_journal_init=0"
                subprocess.run(["mkfs.ext4", "-q", "-F", "-b", "4096", "-L", labels[n],
                                "-U", uuid, "-E", options, "-d", src, output, str(blocks//8)],
                               env=env, check=True)
            else:
                disk.seek(cursor*512)
                with path.open("rb") as source:
                    shutil.copyfileobj(source, disk, 4*MIB)
            if kind == 12:
                path.unlink()
            cursor += blocks
        disk.truncate(cursor*512)
        flash.project_template(mbr, cursor*512)
        disk.seek(0)
        disk.write(mbr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--layout", type=Path, default=Path("layout.json"))
    parser.add_argument("--disk-id", type=lambda value: int(value, 0), required=True)
    parser.add_argument("--root-mib", type=int)
    for number in flash.PROJECT_NUMBERS:
        parser.add_argument(f"--p{number}", type=Path, required=number == 1)
    args = parser.parse_args()
    pack(json.loads(args.layout.read_text()), args.output, args.disk_id,
         {n: path for n in flash.PROJECT_NUMBERS if (path := getattr(args, f"p{n}"))}, args.root_mib)
