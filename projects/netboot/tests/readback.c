/* Exercise the installer's real verification pass without transferring or
 * writing a multi-GiB filesystem. Only the host harness exposes this entry. */
#include "update.c"

bool verify_root(uint64_t size, const uint8_t digest[32])
{
    Artifact file = {.size = size};
    memcpy(file.sha, digest, sizeof(file.sha));
    TransferProgress progress = {.size = size};
    return verified(SLOTS - 1, &file, ROOT_LBA, &progress);
}
