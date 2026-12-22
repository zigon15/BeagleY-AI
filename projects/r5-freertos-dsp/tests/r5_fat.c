/* Exercise the ROM-handoff reader against unmounted SD images. */
#include <stdio.h>
#include "fat_extent.h"

static FILE *card;

static bool readSector(uint32_t lba, uint32_t *data)
{
    return fseek(card, (long)lba * 512, SEEK_SET) == 0 && fread(data, 512, 1, card) == 1;
}

int main(int argc, char **argv)
{
    static uint8_t ram[256 * 1024];
    uint32_t lba, size;
    if (argc != 2 || !(card = fopen(argv[1], "rb")))
        return 2;
    if (!appExtent(readSector, sizeof(ram), &lba, &size))
        return 1;
    if (fseek(card, (long)lba * 512, SEEK_SET) || fread(ram, size, 1, card) != 1)
        return 2;
    return fwrite(ram, size, 1, stdout) != 1;
}
