#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Fast path for a contiguous /app on partition 1. The expandable FAT32
 * image uses 4 KiB clusters, older images use 512-byte clusters. */
typedef bool (*ReadSector)(uint32_t lba, uint32_t *data);

static uint32_t le16(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | (le16(p + 2) << 16);
}

static bool appExtent(ReadSector readSector, uint32_t capacity, uint32_t *lba, uint32_t *bytes)
{
    uint32_t sector[128];
    const uint8_t *p = (const uint8_t *)sector;
    if (!readSector(0, sector) || le16(p + 510) != 0xaa55)
        return false;
    uint32_t start = le32(p + 454), count = le32(p + 458);
    if (!start || !count || start > UINT32_MAX - count ||
        !readSector(start, sector) || le16(p + 510) != 0xaa55 ||
        le16(p + 11) != 512 || (p[13] != 1 && p[13] != 8) || p[16] != 2 || le16(p + 19) ||
        le32(p + 28) != start || le32(p + 32) != count)
        return false;

    uint32_t reserved = le16(p + 14), entries = le16(p + 17);
    uint32_t spc = p[13];
    bool fat32 = entries == 0;
    uint32_t width = fat32 ? 4 : 2;
    uint32_t fat = fat32 ? le32(p + 36) : le16(p + 22);
    if (!reserved || reserved >= count || !fat || fat >= (count - reserved) / 2 ||
        (fat32 && (le16(p + 22) || le32(p + 44) != 2 || le16(p + 40))))
        return false;
    uint32_t root = reserved + 2 * fat, data = root + (entries + 15) / 16;
    if (data < root || data >= count || ((count-data)/spc >= 65525U) != fat32 ||
        (!fat32 && ((count-data)/spc < 4085 || entries < 16)) || !readSector(start + root, sector))
        return false;
    for (unsigned i = 0; i < 16 && p[32 * i]; ++i) {
        const uint8_t *entry = p + 32 * i;
        if (memcmp(entry, "APP        ", 11) || (entry[11] & 0x18))
            continue;
        uint32_t size = le32(entry + 28);
        uint32_t first = le16(entry + 26) | (le16(entry + 20) << 16);
        if (size < 2048 || size > (capacity & ~511U) || first < (fat32 ? 3U : 2U))
            return false;
        uint32_t clusters = ((size+511)/512+spc-1)/spc;
        if (clusters > (count-data)/spc || first-2 > (count-data)/spc-clusters ||
            first > (fat32 ? 0x0ffffff0U : 0xfff0U)-clusters)
            return false;

        /* Check every link, including EOF, before issuing a single CMD18. */
        for (uint32_t n = first; n < first + clusters; ++n) {
            uint32_t index = n * width / 512, offset = n * width % 512;
            if ((n == first || !offset) &&
                (index >= fat || !readSector(start + reserved + index, sector)))
                return false;
            uint32_t next = fat32 ? le32(p + offset) & 0x0fffffffU : le16(p + offset);
            if (n + 1 == first + clusters ? next < (fat32 ? 0x0ffffff8U : 0xfff8U) : next != n + 1)
                return false;
        }
        *lba = start + data + (first - 2)*spc;
        *bytes = size;
        return true;
    }
    return false;
}
