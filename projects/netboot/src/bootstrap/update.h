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
#define PROJECT_SLOTS 6U
#define P4_OP 9U /* 6..8 are the original completion messages */

/* Little-endian wire and disk format shared with deploy.py. Slot 0 is the
 * raw ROM image. The sender cannot specify LBAs or write outside a slot. */
typedef struct {
    uint64_t size;
    uint8_t sha[32];
} Artifact;

/* No host-supplied addresses. P1/P2/P4 are contiguous in that order.
 * A present final partition with sectors == 0 consumes the remainder. */
typedef struct {
    uint32_t sectors;
    uint8_t type, preserve;
    uint16_t reserved;
} Partition;

typedef struct {
    char magic[8];
    char name[32];
    uint32_t layout, reserved;
    Artifact part[SLOTS];
    union {
        uint8_t id[32];                 /* v4 ends here */
        struct {
            Artifact p4;
            Partition partitions[3];
            uint8_t id[32];
        } custom;
    };
} Manifest;

#define LEGACY_SIZE 280U
static inline bool custom_layout(const Manifest *m) { return m->magic[7] == '6'; }
static inline unsigned manifest_size(const Manifest *m) { return custom_layout(m) ? sizeof(*m) : LEGACY_SIZE; }
static inline const uint8_t *manifest_id(const Manifest *m) { return custom_layout(m) ? m->custom.id : m->id; }
static inline unsigned slot_count(const Manifest *m) { return custom_layout(m) ? PROJECT_SLOTS : SLOTS; }
static inline const Artifact *artifact(const Manifest *m, unsigned i)
{
    return i == SLOTS ? &m->custom.p4 : &m->part[i];
}
static inline unsigned slot_op(unsigned slot) { return slot == SLOTS ? P4_OP : slot + 1; }
uint32_t card_capacity(void);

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

#endif
