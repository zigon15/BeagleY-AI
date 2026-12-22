"""Assign Ethernet and nonsecure SAUL PKTDMA to the SRAM-only updater."""

import struct
import sys
from pathlib import Path

cfg, out = map(Path, sys.argv[1:])
rom = (cfg / "boardcfg_blob.bin").read_bytes()
sbl = (cfg / "boardcfg_sbldata_blob.bin").read_bytes()
# Both combined board configs and the linked direct SCI client contain the
# same RM table. Reject other SDK layouts instead of changing arbitrary bytes.
kind, offset, size = struct.unpack_from("<HHH", sbl, 10)
old = sbl[offset:offset + size]
if kind != 12 or len(old) != size:
    sys.exit("Invalid J722S RM board configuration")
new = old
for start, count, resource in [(19, 32, 1937), (118, 6, 1943),  # TX/RX rings
                               (19, 4, 1956), (19, 1, 1963), (19, 6, 1964)]:  # TX/RX channels, flow
    entry = struct.pack("<HHHBB", start, count, resource, 38, 0)
    if new.count(entry) != 1:
        sys.exit(f"Missing or ambiguous CPSW allocation {resource}")
    new = new.replace(entry, entry[:6] + bytes([36, 0]))

# A53 host 12 is offline. SAUL TX1 and RX2/3 are disjoint from CPSW
# and the secure firmware threads. Both RX channels share a flow range.
for start, count, subtype in [(91, 8, 0x13), (142, 8, 0x1a), (142, 8, 0x1b),
                              (28, 1, 0x26), (22, 1, 0x31), (43, 8, 0x32),
                              (23, 1, 0x33), (43, 8, 0x34)]:
    entry = struct.pack("<HHHBB", start, count, (30 << 6) | subtype, 12, 0)
    if new.count(entry) != 1:
        sys.exit(f"Missing or ambiguous SAUL allocation {subtype:#x}")
    new = new.replace(entry, entry[:6] + bytes([36, 0]))

for filename, data in [("boardcfg_blob.bin", rom), ("boardcfg_sbldata_blob.bin", sbl),
                       ("sbl-net.bin", (out / "sbl.bin").read_bytes())]:
    if data.count(old) != 1:
        sys.exit(f"Expected one RM table in {filename}")
    (out / filename).write_bytes(data.replace(old, new))
