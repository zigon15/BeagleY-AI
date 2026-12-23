"""Build a sector-addressed model catalog and payload for project partition 2."""

import hashlib
import struct
import sys
import tarfile
from pathlib import Path

SEG = "opt/model_zoo/ONR-SS-8610-deeplabv3lite-mobv2-ade20k32-512x512/artifacts/subgraph_0_tidl_"
YOLO = "opt/model_zoo/ONR-OD-8200-yolox-nano-lite-mmdet-coco-416x416/artifacts/subgraph_0_tidl_"
PARTS = {
    SEG+"net.bin": ("net.bin", "91e79ace031ac5796f1f3591cb85cfa068a579a254fbb5dc5fce611ba955a62a"),
    SEG+"io_1.bin": ("io_1.bin", "5499022613029fcb746ceda02ff4bc84fd4039bbb13289e0c54cffbcf5035eea"),
    YOLO+"net.bin": ("yolo.bin", "14ce6390e5a59dfccb01e3732c6d972a0cfae7988601444ecb0fc9bb28a2915c"),
    YOLO+"io_1.bin": ("yolo_io.bin", "cd9d8903a57d79e144ffc194a31ea902326852478fcf9dc74911f1c0de607a9e"),
    "opt/edgeai-test-data/images/0000.jpg": ("elephant.jpg", "0bcc43c34bbd763865b0cd0e5c241aa4c9f31c060bb7cbee919540490088f780"),
}
SECTOR = 512
PAGE = 4096
ENTRY = struct.Struct("<24sII32s")
CACHE_BASE = 0xB9000000
CACHE_BYTES = 128 << 20


def extract(archive, dest):
    remaining = set(PARTS)
    with tarfile.open(archive, "r|xz") as source:
        for member in source:
            name = member.name.removeprefix("./")
            if name not in remaining or not member.isfile() or member.size > CACHE_BYTES:
                continue
            data = source.extractfile(member).read()
            filename, digest = PARTS[name]
            if hashlib.sha256(data).hexdigest() != digest:
                raise SystemExit(f"Unexpected {name} in {archive}")
            (dest / filename).write_bytes(data)
            remaining.remove(name)
            if not remaining:
                return
    raise SystemExit(f"Missing TI artifacts: {remaining}")


def assets(folder):
    for name, digest in PARTS.values():
        data = (folder / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise SystemExit(f"Invalid {name}")
        if name == "elephant.jpg":
            name = "elephant.bin"
            data = (folder / name).read_bytes()
            if len(data) != 416*416*3:
                raise SystemExit("Invalid YOLO test tensor")
        yield name, data


def pack(folder):
    """P2 contains no physical addresses. Pin its catalog in the signed WKUP image."""
    lines = ["#pragma once", f"#define MODEL_CACHE_BASE 0x{CACHE_BASE:08x}UL",
             f"#define MODEL_CACHE_BYTES {CACHE_BYTES}U", f"#define MODEL_COUNT {len(PARTS)}U"]
    index = bytearray(PAGE)
    with (folder / "data.img").open("wb") as out:
        out.write(index)
        for i, (name, data) in enumerate(assets(folder)):
            offset = out.tell()
            if not data or len(data) % 4 or offset + len(data) > CACHE_BYTES:
                raise ValueError(f"Invalid model extent: {name}")
            ENTRY.pack_into(index, 16+i*ENTRY.size, name.encode(), offset//SECTOR,
                            len(data), hashlib.sha256(data).digest())
            key = Path(name).stem.upper()
            lines += [f"#define MODEL_{key}_INDEX {i}U",
                      f"#define MODEL_{key}_ADDR (MODEL_CACHE_BASE + {offset}U)",
                      f"#define MODEL_{key}_BYTES {len(data)}U"]
            out.write(data)
            out.write(bytes(-len(data) % PAGE))
        struct.pack_into("<8sII", index, 0, b"BYAIMD01", out.tell()//SECTOR, len(PARTS))
        out.seek(0)
        out.write(index)
    digest = ",".join(map(str, hashlib.sha256(index).digest()))
    lines.append("#define MODEL_CATALOG_SHA256 {" + digest + "}")
    (folder / "model_layout.h").write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    {"extract": extract, "pack": pack}[sys.argv[1]](*map(Path, sys.argv[2:]))
