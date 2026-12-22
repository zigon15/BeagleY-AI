"""Pack the MCU+ SDK's five-tap DSS V3 filters for direct register writes."""

import re
import sys
from pathlib import Path


def table(source, name):
    match = re.search(r"\bgScalerCoef" + name + r"\s*=\s*\{(.*?)\};", source, re.S)
    if not match:
        raise ValueError(f"Missing TI filter {name}")
    rows = [list(map(int, row.split(","))) for row in re.findall(r"\{([^}]+)\}", match[1])]
    if len(rows) != 3 or any(len(row) != 16 for row in rows):
        raise ValueError(f"Unexpected TI filter shape: {name}")
    c0, c1, c2 = rows
    if c0[9:] != c0[7:0:-1] or any(not 0 <= x <= 1023 for x in c0):
        raise ValueError(f"Invalid symmetric center taps: {name}")
    if any(not -512 <= x <= 511 for x in c1 + c2):
        raise ValueError(f"Invalid signed side taps: {name}")
    packed = [((a & 1023) << 10) | ((b & 1023) << 20) for a, b in zip(c1, c2)]
    return ", ".join(map(str, c0[:9])), ", ".join(f"0x{x:08x}" for x in packed)


source = Path(sys.argv[1]).read_text()
for name in ("UpScale5TapM16", "DownScale5TapM20", "DownScale5TapM28"):
    center, side = table(source, name)
    print(f"static const DssFilter filter{name[-3:]} = {{\n    {{{center}}},\n    {{{side}}}\n}};")
