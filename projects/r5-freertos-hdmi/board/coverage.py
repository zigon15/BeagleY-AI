"""Generate the MCU's Q8 stroke radii, indexed by width and absolute slope."""

from math import isqrt

print("static const uint16_t radiusTable[8][257] = {")
for width in range(1, 9):
    # floor(128 * width * sqrt(1 + (i/256)^2)) + half a pixel
    row = [isqrt(width * width * (256 * 256 + i * i)) // 2 + 128 for i in range(257)]
    print("    {" + ",".join(map(str, row)) + "},")
print("};")
