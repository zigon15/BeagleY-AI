#ifndef NETBOOT_UPDATE_H
#define NETBOOT_UPDATE_H

#include <stdbool.h>
#include <stdint.h>
#include "layout.h"
#include "progress.h"

#define SECTOR 512U
#define UPDATER_SECTORS (PROJECT_LBA - FAT_LBA)
#define TRANSFER_CAPACITY (128U * 1024U)
#define SLOTS 5U

/* Little-endian wire and disk format shared with deploy.py. Slot 0 is the
 * raw ROM image. The sender cannot specify LBAs or write outside a slot. */
typedef struct {
    uint64_t size;
    uint8_t sha[32];
} Artifact;

typedef struct {
    char magic[8];
    char name[32];
    uint32_t layout, reserved;
    Artifact part[SLOTS];
    uint8_t id[32];
} Manifest;

typedef bool (*Fetch)(unsigned slot, uint64_t offset, uint8_t *dest, uint32_t bytes);

/* One-sector metadata writes and aligned sequential data I/O. */
bool card_read(uint32_t lba, void *data, uint32_t blocks);
bool card_write_allowed(uint32_t lba, uint32_t blocks);
bool card_write(uint32_t lba, const void *data, uint32_t blocks);
bool layout_ok(uint32_t blocks);
uint8_t *transfer_buffer(unsigned index);
bool test_transfer_buffers(void);
bool sd_write_benchmark(void);
void sram_sync(void *data, uint32_t size);
bool manifest_valid(const Manifest *m);
bool boot_verified(Manifest *image);
void netboot_sd_poll(void);
void network_poll(const uint8_t *dest);
void network_service(void);
void hash_benchmark(bool hmac);
bool network_benchmark(void);
bool network_benchmark_plain(void);
/* The menu reads metadata only. Boot with cached() or the one-shot verified handoff. */
bool installed_manifest(Manifest *image);
bool cached(Manifest *installed);
bool install(const Manifest *target, Fetch fetch, bool force, TransferProgress *progress);
bool restore_local(void);
bool network_update(void);
void update_log(const char *message);
void report_lease(uint32_t ip);

#endif
