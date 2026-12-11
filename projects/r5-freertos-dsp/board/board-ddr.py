"""Translate BeagleBoard's DDR register values into MCU+ SDK's register/value arrays."""

import re
import sys
from pathlib import Path

board, soc = (Path(arg).read_text() for arg in sys.argv[1:])
print(board)  # PLL frequencies, register defines, and upstream license.
for block, array in [("CTL", "ctl"), ("PI", "phyIndep"), ("PHY", "phy")]:
    # The PHY register space is sparse: use only the writable J722S register IDs.
    name = f"DDRSS_{array}RegNum"
    definition = re.search(rf"uint16_t {name}\[\]\s*=\s*\{{([^}}]+)\}};", soc)
    if definition is None:
        sys.exit(f"Missing SDK register table {name}")
    indices = re.findall(r"\d+", definition[1])
    print(definition[0])
    count_name = "PHY_INDEP" if block == "PI" else block
    print(f"#define DDRSS_{count_name}_REG_INIT_COUNT {len(indices)}U")
    print(f"uint32_t DDRSS_{array}Reg[] = {{")
    for index in indices:
        print(f"    DDRSS_{block}_{index}_DATA,")
    print("};")
