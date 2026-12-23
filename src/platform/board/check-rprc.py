"""Verify J722S core images and keep every section inside its linked memory."""

from pathlib import Path
import struct
import sys

regions = {
    "wkup": [(0,0x8000),(0x41010000,0x41018000),(0xa0200000,0xa1000000)],
    "mcu": [(0,0x8000),(0x41010000,0x41014000),(0xa1200000,0xa2000000)],
    "dsp": [(0xa3000000,0xa4000000)],
}

expected = int(sys.argv[1], 0)
for path in sys.argv[2:]:
    image = Path(path).read_bytes()
    if len(image) < 20 or image[:4] != b"RPRC":
        sys.exit(f"{path}: invalid RPRC header")
    entry, _, count, version = struct.unpack_from("<4I",image,4)
    if version != expected:
        sys.exit(f"{path}: RPRC version {version:#010x}, expected SDK version {expected:#010x}")
    pos = 20
    spans = []
    for _ in range(count):
        if pos+20 > len(image):
            sys.exit(f"{path}: missing RPRC section")
        start, high, size = struct.unpack_from("<3I",image,pos)
        end = start+size
        if high or not size or not any(lo <= start and end <= hi for lo,hi in regions[Path(path).stem]):
            sys.exit(f"{path}: invalid load range {start:#x}..{end:#x}")
        if any(start < hi and lo < end for lo,hi in spans):
            sys.exit(f"{path}: overlapping RPRC sections")
        spans.append((start,end))
        pos += 20+size
    if pos != len(image) or not any(lo <= entry < hi for lo,hi in spans):
        sys.exit(f"{path}: invalid RPRC length or entry")
