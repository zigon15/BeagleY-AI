"""Identify the matching in-SRAM application certificate before DDR is safe."""

import sys
from pathlib import Path

image = Path(sys.argv[1]).read_bytes()
length = 4 + int.from_bytes(image[2:4], "big")
if image[:2] != b"\x30\x82" or not 256 < length < 2048 or image[length:length + 4] != b"MSTR":
    sys.exit("Expected a TI X.509 signed multicore image")

# TI's load extension (1.3.6.1.4.1.294.1.35): the fixed SDK encoding of
# destAddr and authInPlace=2. Mode 0 would write DDR during training.
load = bytes.fromhex("06092b0601040182260123 040b 3009 0404 c2000000 020102")
if image[:length].count(load) != 1:
    sys.exit("Expected authentication to move the payload to the certificate start")

print(f"#define SIGNED_APP_BYTES {len(image)}U")
print("static const uint8_t appCert[] = {")
for offset in range(0, length, 16):
    print("    " + ", ".join(map(str, image[offset:min(offset + 16, length)])) + ",")
print("};")
