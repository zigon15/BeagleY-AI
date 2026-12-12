"""Translate BeagleBoard's DDR register values into MCU+ SDK's register/value arrays."""

import re
import sys
from pathlib import Path

board, soc = (Path(arg).read_text() for arg in sys.argv[1:])
# The BeagleY-AI profile rounds both fast setpoints to 933 MHz. SCI direct
# requests exact Hz; use J722S PLL12's 1866.5 MHz / 2 entry. Keep the board's
# three frequency handshakes and LPDDR4 timing/PHY data, not the EVM's.
for index in (1, 2):
    name = f"DDRSS_PLL_FREQUENCY_{index}"
    rate = re.search(rf"^#define\s+{name}\s+(\d+)$", soc, re.M)
    if not rate or rate[1] != "933250000":
        sys.exit(f"Unexpected SDK clock for {name}")
    board, count = re.subn(rf"^#define\s+{name}\s+933000000$", f"#define {name} {rate[1]}", board, flags=re.M)
    if count != 1:
        sys.exit(f"Unexpected BeagleY-AI clock for {name}")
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
