"""Convert checked standalone SD images into Boot Manager deployment bundles."""

import hashlib
import os
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

from . import deploy
import flash

SECTOR = 512
CONVERTER_VERSION = 6
RAW = ("tiboot3.bin", "tispl.bin", "u-boot.img")
EXTLINUX = "extlinux/extlinux.conf"


def _tool(command, image, *args, data=None):
    executable = shutil.which(command) or deploy.HERE.parents[1] / "sdk/mtools/usr/bin" / command
    result = subprocess.run(
        [executable, "-i", image, *args], input=data, capture_output=True,
        env=dict(os.environ, TZ="UTC", LC_ALL="C", SOURCE_DATE_EPOCH="946684800"),
    )
    if result.returncode:
        raise ValueError(f"{command} failed on {image}: {result.stderr.decode(errors='replace').strip()}")
    return result.stdout


def _partitions(disk, project_data=False):
    """Accept FAT P1 plus optional Linux ext4 or explicitly declared raw RTOS P2."""
    length = os.fstat(disk.fileno()).st_size
    disk.seek(0)
    mbr = disk.read(SECTOR)
    if length % SECTOR or mbr[510:] != b"\x55\xaa" or any(mbr[478:510]):
        raise ValueError("Expected a sector-aligned MBR image with one or two primary partitions")
    active, kind, start, count = struct.unpack_from("<B3xB3xII", mbr, 446)
    if (active != 0x80 or kind not in (0x04, 0x06, 0x0e, 0x0b, 0x0c) or
            not start or not count or (start + count) * SECTOR > length):
        raise ValueError("Invalid or unsupported boot partition: expected active FAT16/FAT32 P1")

    disk.seek(start * SECTOR)
    bpb = disk.read(SECTOR)
    sectors = struct.unpack_from("<H", bpb, 19)[0] or struct.unpack_from("<I", bpb, 32)[0]
    if (bpb[510:] != b"\x55\xaa" or struct.unpack_from("<H", bpb, 11)[0] != SECTOR or
            not 0 < sectors <= count):
        raise ValueError("Invalid FAT boot sector or filesystem larger than P1")
    if not any(mbr[462:478]):
        if project_data:
            raise ValueError("Missing RTOS data partition P2")
        return start, None

    flag, kind, root, blocks = struct.unpack_from("<B3xB3xII", mbr, 462)
    if project_data:
        if (flag or kind != 0xda or root < start + count or not blocks or
                (root + blocks) * SECTOR != length or blocks * SECTOR > deploy.LIMITS["rootfs.ext4"]):
            raise ValueError("Invalid RTOS data partition P2")
        return start, (root * SECTOR, blocks * SECTOR)
    if (flag or kind != 0x83 or root < start + count or blocks < 4 or
            (root + blocks) * SECTOR > length):
        raise ValueError("Invalid, overlapping or truncated Linux root partition P2")
    if blocks * SECTOR > deploy.LIMITS["rootfs.ext4"]:
        raise ValueError("rootfs.ext4 exceeds the Boot Manager's rootfs seed slot")
    disk.seek(root * SECTOR + 1024)
    flash.check_ext4(disk.read(1024), blocks * SECTOR)
    return start, (root * SECTOR, blocks * SECTOR)


def _boot_files(source, start, limit=None):
    """Read the FAT tree directly from the image, never from the build's staging tree."""
    fat = f"{source}@@{start * SECTOR}"
    names = _tool("mdir", fat, "-b", "-s", "-a", "::/").decode().splitlines()
    files = {}
    paths = {}
    payload = 0
    for entry in names:
        name = entry.removeprefix("::/").rstrip("/")
        if (not entry.startswith("::/") or any(p in ("", ".", "..") for p in name.split("/"))
                or any(c in name for c in ":\\*?[]") or name.casefold() in paths):
            raise ValueError(f"Ambiguous or unsupported FAT entry: {entry!r}")
        key = name.casefold()
        paths[key] = name
        if entry.endswith("/"):
            files[name] = None
            continue
        data = _tool("mcopy", fat, entry, "-")
        if key in RAW:
            if not 0 < len(data) <= deploy.LIMITS[key]:
                raise ValueError(f"Invalid size for {key}")
        else:
            payload += len(data)
            if payload > (limit or deploy.LIMITS["boot.img"]):
                raise ValueError("Project boot files exceed the FAT32 slot")
        files[name] = data
    return files, paths


def _split_boot(files, paths, linux):
    """Classify by contents, not project name. Bootloader files travel in raw slots."""
    def required(key):
        if key not in paths or not files.get(paths[key]):
            raise ValueError(f"Missing or empty boot file: {key}")
        return paths[key]

    if "app" in paths:
        if linux or any(key in paths for key in (*RAW[1:], EXTLINUX)):
            raise ValueError("Ambiguous SD image: both RTOS and Linux boot content")
        required("app")
    elif not linux:
        raise ValueError("Unsupported SD image: expected an RTOS app or Linux rootfs")
    else:
        config = required(EXTLINUX)
        text = files[config].decode()
        for directive in ("linux|kernel", "fdt"):
            refs = re.findall(rf"(?im)^[ \t]*(?:{directive})[ \t]+(\S+)", text)
            if not refs:
                raise ValueError(f"Missing {directive} directive in {EXTLINUX}")
            for ref in refs:
                required(ref.lstrip("/").casefold())
        files[config] = deploy.linux_config(files[config])
        env = paths.get("uenv.txt", "uEnv.txt")
        if files.get(env, b"") is None:
            raise ValueError("Expected uEnv.txt to be a file")
        files[env] = deploy.linux_env(files.get(env, b""), files[config])

    loaders = RAW if linux else RAW[:1]
    return {key: files.pop(required(key)) for key in loaders}


def _make_fat(path, files, sectors=None, label="PROJECT", expandable=False):
    # The BPB describes the whole slot. Starting with one sector lets mtools
    # extend the file up to the last allocated cluster, including zero padding.
    path.write_bytes(bytes(SECTOR))
    sectors = sectors or deploy.LIMITS["boot.img"] // SECTOR
    start = deploy.LAYOUT["PROJECT_LBA"]
    _tool("mformat", path, "-F", *(["-c", "8"] if expandable else []),
          "-T", str(sectors), "-H", str(start),
          "-N", hex(deploy.LAYOUT["DISK_ID"]), "-v", label, "::")
    for name in sorted(files, key=str.casefold):
        dest = "::/" + name
        if files[name] is None:
            _tool("mmd", path, dest)
        else:
            _tool("mcopy", path, "-", dest, data=files[name])
    size = path.stat().st_size
    if size % SECTOR or size > sectors * SECTOR:
        raise ValueError("Invalid or oversized project FAT32 image")
    for name, data in files.items():
        if data is not None and _tool("mcopy", path, "::/" + name, "-") != data:
            raise ValueError(f"FAT32 readback failed: {name}")


def _convert(source, disk, boot_start, root, stage, metadata, standalone, project_data, template):
    files, paths = _boot_files(source, boot_start, template[1][0][2]*512 if template else None)
    if standalone:
        if set(paths) != {"tiboot3.bin"} or not files[paths["tiboot3.bin"]]:
            raise ValueError("Standalone firmware requires only tiboot3.bin on the FAT partition")
        loaders = {"tiboot3.bin": files[paths["tiboot3.bin"]]}
    else:
        loaders = _split_boot(files, paths, root is not None and not project_data)
        if template:
            spec, ranges, sizes = template
            disk.seek(boot_start * SECTOR)
            bpb = disk.read(SECTOR)
            label = bpb[71:82].decode("ascii").strip()
            _make_fat(stage / "boot.img", files, ranges[0][2], label, not any(spec[:4]))
        else:
            _make_fat(stage / "boot.img", files)
    for name, data in loaders.items():
        (stage / name).write_bytes(data)
    if template:
        next_start = deploy.LAYOUT["PROJECT_LBA"] + ranges[0][2]
        names = deploy.slot_names(project_data, True)
        for i in (1, 2):
            kind, start, sectors = ranges[i]
            if not kind:
                continue
            disk.seek(start*SECTOR)
            with (stage / names[i+3]).open("wb") as output:
                if kind == 12:
                    output.write(flash.grow_fat32(disk.read(sizes[i]), next_start, sectors))
                else:
                    flash.copy_bytes(disk, output, sizes[i])
            next_start += sectors
    elif root:
        # The project owns the contents; only the starting LBA changes.
        offset, remaining = root
        disk.seek(offset)
        with (stage / (deploy.DATA_FILE if project_data else "rootfs.ext4")).open("wb") as output:
            while remaining:
                chunk = disk.read(min(remaining, 4 << 20))
                if not chunk:
                    raise ValueError("Truncated rootfs partition")
                output.write(chunk)
                remaining -= len(chunk)
    with (stage / "build-info.txt").open("w") as info:
        info.write(metadata)
        for name in deploy.slot_names(project_data, bool(template)):
            path = stage / name
            if path.is_file():
                with path.open("rb") as artifact:
                    print(f"{hashlib.file_digest(artifact, 'sha256').hexdigest()}  {name}", file=info)


def prepare(name, source):
    """Verify, convert or reuse, and snapshot under the caller's exclusive project lock."""
    build = source.parent.parent
    folder = build / "deploy"
    info = source.with_name("build-info.txt").read_text()
    with source.open("rb") as disk:
        digest = hashlib.file_digest(disk, "sha256").hexdigest()
        deploy.verify_checksum(info, source, digest)
        template = flash.project_template(flash.read_sector(disk, 0), os.fstat(disk.fileno()).st_size)
        project_data = deploy.DATA_TAG in info.splitlines()
        if template:
            spec, ranges, sizes = template
            if project_data:
                raise ValueError("Conflicting project layouts")
            flash.check_volumes(disk,ranges,sizes)
            start = ranges[0][1]
            root = ranges[1] if ranges[1][0] else None
            # An RTOS app can also own an ext4 data volume. Only Linux
            # boot content makes an ext4 P2 a root filesystem.
            project_data = bool(root)
            if root and root[0] == 0x83:
                entries = _tool("mdir", f"{source}@@{start*SECTOR}", "-b", "-a", "::/")
                project_data = b"::/app" in entries.lower().splitlines()
        else:
            start, root = _partitions(disk, project_data)
        # A missing RTOS app must never silently become a loader-only install.
        standalone = "Netboot payload: tiboot3.bin only" in info.splitlines()
        if standalone and (project_data or template):
            raise ValueError("Loader-only firmware cannot contain project data")
        if standalone and root:
            raise ValueError("Standalone firmware cannot contain a Linux root partition")
        kind = "Firmware" if standalone else "Linux" if root and not project_data else "RTOS"
        geometry = hashlib.sha256((deploy.HERE / "layout.env").read_bytes()).hexdigest()
        metadata = (f"{deploy.LAYOUT_TAG}\n{deploy.SOURCE_TAG}{digest}\n"
                    f"Converter version: {CONVERTER_VERSION}\nLayout SHA-256: {geometry}\n"
                    f"Image type: {kind}\n")
        expected = set(deploy.LIMITS) if kind == "Linux" else {"tiboot3.bin", "boot.img"}
        if project_data:
            metadata += deploy.DATA_TAG + "\n"
            expected.add(deploy.DATA_FILE)
        if template:
            metadata += deploy.SPEC_TAG + spec.hex() + "\n"
            if ranges[2][0]:
                expected.add(deploy.P4_FILE)
        if standalone:
            expected = {"tiboot3.bin"}
        try:
            if ((folder / "build-info.txt").read_text().startswith(metadata) and
                    {p.name for p in folder.iterdir()} == expected | {"build-info.txt"}):
                snapshot = deploy.read_bundle(name, folder)
                print(f"Reusing verified {kind} conversion: {folder}")
                return snapshot
        except (FileNotFoundError, ValueError):
            pass  # Missing or damaged cache: regenerate from the verified SD image.

        print(f"Converting {kind} image: {source}", flush=True)
        with tempfile.TemporaryDirectory(dir=build, prefix=".convert.") as work:
            stage = Path(work) / "deploy"
            stage.mkdir()
            _convert(source, disk, start, root, stage, metadata, standalone, project_data, template)
            snapshot = deploy.read_bundle(name, stage)
            old = Path(work) / "previous"
            try:
                if folder.exists():
                    folder.rename(old)
                stage.rename(folder)
            except BaseException:
                if old.exists() and not folder.exists():
                    old.rename(folder)
                raise
            return snapshot
