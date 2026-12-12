"""Check the combined WKUP/Device Manager and C75 headers before signing."""

import sys

expected = int(sys.argv[1], 0)
for path in sys.argv[2:]:
    with open(path, "rb") as image:
        header = image.read(20)  # TI Bootloader_RprcFileHeader
    if len(header) != 20 or header[:4] != b"RPRC":
        sys.exit(f"{path}: invalid RPRC header")
    version = int.from_bytes(header[16:20], "little")
    if version != expected:
        sys.exit(f"{path}: RPRC version {version:#010x}, expected SDK version {expected:#010x}")
