"""Move the offline A53's first MAIN PKTDMA SAUL group to the WKUP R5F."""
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
# RX0/1 share a flow range and the corresponding receive rings.
new = old
for start, count, subtype in [(83, 8, 0x12), (134, 8, 0x18), (134, 8, 0x19),
                              (27, 1, 0x25), (20, 1, 0x2d), (35, 8, 0x2e),
                              (21, 1, 0x2f), (35, 8, 0x30)]:
    entry = struct.pack("<HHHBB", start, count, (30 << 6) | subtype, 12, 0)
    if new.count(entry) != 1:
        sys.exit(f"Missing or ambiguous SAUL allocation {subtype:#x}")
    new = new.replace(entry, entry[:6] + bytes([36, 0]))

for name, data in [("boardcfg_blob.bin", rom), ("boardcfg_sbldata_blob.bin", sbl),
                   ("sha.bin", (out / "sbl.bin").read_bytes())]:
    if data.count(old) != 1:
        sys.exit(f"Expected one RM table in {name}")
    (out / name).write_bytes(data.replace(old, new))
