"""Give this firmware's WKUP R5F nonsecure SAUL TX1 and RX2/3 only."""
import struct
import sys
from pathlib import Path

cfg, out = map(Path, sys.argv[1:])
rom = (cfg / "boardcfg_blob.bin").read_bytes()
sbl = (cfg / "boardcfg_sbldata_blob.bin").read_bytes()
kind, offset, size = struct.unpack_from("<HHH", sbl, 10)
old = sbl[offset:offset + size]
if kind != 12 or len(old) != size:
    sys.exit("Invalid J722S RM board configuration")

# DMASS0_PKTDMA_0 (device 30), subtypes from tisci_resasg_types.h.
# RX2/3 share a flow range and the corresponding receive rings.
new = old
for start, count, subtype in [(91, 8, 0x13), (142, 8, 0x1a), (142, 8, 0x1b),
                              (28, 1, 0x26), (22, 1, 0x31), (43, 8, 0x32),
                              (23, 1, 0x33), (43, 8, 0x34)]:
    entry = struct.pack("<HHHBB", start, count, (30 << 6) | subtype, 12, 0)
    if new.count(entry) != 1:
        sys.exit(f"Missing or ambiguous SAUL allocation {subtype:#x}")
    new = new.replace(entry, entry[:6] + bytes([36, 0]))

for name, data in [("boardcfg_blob.bin", rom), ("boardcfg_sbldata_blob.bin", sbl),
                   ("sha.bin", (out / "sbl.bin").read_bytes())]:
    if data.count(old) != 1:
        sys.exit(f"Expected one RM table in {name}")
    (out / name).write_bytes(data.replace(old, new))
