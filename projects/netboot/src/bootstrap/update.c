#include <stddef.h>
#include <string.h>
#include <mbedtls/sha256.h>
#include "ethernet.h"
#include "update.h"

enum { PENDING = 0, READY = 1, RETAINED_V1 = 0x31544c53 }; /* SLT1 */
typedef struct {
    char magic[8];
    uint32_t generation, state;
    Manifest image;
    /* Inside the v1 record's hashed padding. Slot 0 is always replaced;
     * the other slots can outlive a loader-only or RTOS installation. */
    uint32_t cache_tag;
    Artifact retained[SLOTS - 1];
    uint8_t reserved[60];
    uint8_t sha[32];
} Record;

_Static_assert(sizeof(Manifest) == 256 && sizeof(Record) == SECTOR &&
               offsetof(Record, sha) == 480, "wire format");
_Static_assert(0 < META0 && META0 < META1 && META1 < TISPL_LBA &&
               TISPL_LBA < UBOOT_LBA && UBOOT_LBA < RAW_LBA &&
               RAW_LBA < LOCAL_LBA && LOCAL_LBA + 1 + (LOCAL_LBA - RAW_LBA) <= FAT_LBA &&
               FAT_LBA < PROJECT_LBA && PROJECT_LBA < ROOT_LBA && ROOT_LBA < END_LBA,
               "overlapping SD regions");
_Static_assert(RAW_LBA * SECTOR == 0x400000, "ROM raw fallback address");

/* Transfer limits describe the compact seed, not the grown Linux filesystem. */
static const struct { uint32_t start, end; } slots[SLOTS] = SLOT_BOUNDS;
static uint32_t card_blocks; /* Zero until the MBR and fixed P3 are validated. */
static uint8_t buffer[SECTOR] __attribute__((aligned(128)));
/* Bank 1 is NOLOAD: initialize full ECC words before the first read.
 * Bank 0 remains available for TI's HSM staging. */
static uint64_t bulk[2][TRANSFER_CAPACITY / sizeof(uint64_t)]
    __attribute__((section(".bulk"), aligned(128)));
static uint8_t verified_id[32];
static bool just_verified;

uint8_t *transfer_buffer(unsigned index)
{
    return (uint8_t *)bulk[index];
}

/* Fill both buffers before checking either, to catch address aliasing. */
bool test_transfer_buffers(void)
{
    const unsigned count = TRANSFER_CAPACITY / sizeof(uint64_t);
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint64_t pattern = pass ? 0x55aa55aa55aa55aaULL : 0xaa55aa55aa55aa55ULL;
        for (unsigned b = 0; b < 2; ++b) {
            volatile uint64_t *words = bulk[b];
            for (unsigned i = 0; i < count; ++i)
                words[i] = pattern ^ (b * count + i);
        }
        sram_sync(bulk, sizeof(bulk));
        for (unsigned b = 0; b < 2; ++b) {
            volatile uint64_t *words = bulk[b];
            for (unsigned i = 0; i < count; ++i)
                if (words[i] != (pattern ^ (b * count + i)))
                    return false;
        }
    }
    return true;
}

/* Each driver write must fit in one journal sector or one deployment slot.
 * Compare against remaining space so a request cannot wrap around the card. */
bool card_write_allowed(uint32_t lba, uint32_t blocks)
{
    if (!card_blocks || !blocks)
        return false;
    if (lba == META0 || lba == META1)
        return blocks == 1;
    if (lba >= ROOT_LBA)
        return lba < card_blocks && blocks <= card_blocks - lba;
    for (unsigned i = 0; i < SLOTS; ++i) {
        if (lba >= slots[i].start && lba < slots[i].end)
            return blocks <= slots[i].end - lba;
    }
    return false;
}

static bool hash_matches(const void *data, size_t bytes, const uint8_t expected[32])
{
    uint8_t digest[32];
    mbedtls_sha256_ret(data, bytes, digest, 0);
    return memcmp(digest, expected, sizeof(digest)) == 0;
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool layout_ok(uint32_t blocks)
{
    card_blocks = 0;
    just_verified = false;
    if (blocks < END_LBA || !card_read(0, buffer, 1) ||
        le32(buffer + 440) != DISK_ID || buffer[510] != 0x55 || buffer[511] != 0xaa)
        return false;
    /* The ROM boots active entry 3 at 8 MiB. Only entry 2 scales with the card. */
    const struct { uint32_t start, size; uint8_t type, active; } partitions[] = {
        {PROJECT_LBA, ROOT_LBA - PROJECT_LBA, 0x0c, 0},
        {ROOT_LBA, blocks - ROOT_LBA, 0x83, 0},
        {FAT_LBA, UPDATER_SECTORS, 0x0e, 0x80},
    };
    for (unsigned i = 0; i < 3; i++) {
        const uint8_t *p = buffer + 446 + 16 * i;
        if (p[0] != partitions[i].active || p[4] != partitions[i].type ||
            le32(p + 8) != partitions[i].start || le32(p + 12) != partitions[i].size)
            return false;
    }
    /* Only P3 must be intact. P1/P2 may contain an interrupted installation. */
    if (memcmp(buffer + 494, (const uint8_t[16]){0}, 16) ||
        !card_read(FAT_LBA, buffer, 1) || buffer[510] != 0x55 || buffer[511] != 0xaa ||
        buffer[11] != 0 || buffer[12] != 2 || le32(buffer + 28) != FAT_LBA ||
        le32(buffer + 32) != UPDATER_SECTORS || memcmp(buffer + 43, "NETBOOT    FAT16   ", 19))
        return false;
    card_blocks = blocks;
    return true;
}

bool manifest_valid(const Manifest *m)
{
    if (memcmp(m->magic, "BYAI-v01", 8) || m->layout != DISK_ID || !m->name[0] ||
        m->name[31] || m->part[0].size < SECTOR ||
        !hash_matches(m, offsetof(Manifest, id), m->id))
        return false;
    for (unsigned i = 0; i < SLOTS; i++) {
        if (m->part[i].size > (slots[i].end - slots[i].start) * SECTOR)
            return false;
    }
    return true;
}

static bool valid_record(const Record *r)
{
    return !memcmp(r->magic, "BYAI-rec", 8) && r->state <= READY &&
           hash_matches(r, offsetof(Record, sha), r->sha) && manifest_valid(&r->image);
}

static bool latest(Record *r)
{
    Record other;
    if (!card_read(META0, r, 1) || !card_read(META1, &other, 1))
        return false;
    bool first = valid_record(r);
    if (valid_record(&other)) {
        if (!first || other.generation > r->generation)
            *r = other;
        else if (other.generation == r->generation && memcmp(r, &other, sizeof(other)))
            return false;
    } else if (!first) {
        memset(r, 0, sizeof(*r)); /* recovery only */
    }
    return true;
}

/* Both copies must say PENDING before any slot is modified. An interrupted
 * install can be retried from either source, but can never boot a mixed set. */
static bool publish(Record *r, uint32_t state)
{
    r->state = state;
    r->generation++;
    mbedtls_sha256_ret((uint8_t *)r, offsetof(Record, sha), r->sha, 0);
    const uint32_t copies[] = {META0, META1};
    for (unsigned i = 0; i < 2; ++i) {
        if (!card_write(copies[i], r, 1) || !card_read(copies[i], buffer, 1) ||
            memcmp(r, buffer, SECTOR))
            return false;
    }
    return true;
}

/* During a write the CPU and ADMA only read data. During a read data is
 * the previous, completed buffer. In either case hash strictly in file order. */
typedef struct {
    mbedtls_sha256_context *hash;
    const uint8_t *data, *next;
    uint32_t limit, done, prefetched;
} HashWork;
static HashWork pending;

static void hash_bytes(mbedtls_sha256_context *hash, const uint8_t *data, uint32_t count)
{
    uint32_t start = microseconds();
    mbedtls_sha256_update_ret(hash, data, count);
    perf.hash += microseconds() - start;
}

/* Bound each polling slice to one frame and one KiB of SHA. V3 receives
 * and hashes the next window in network_poll; legacy transfers and SD
 * readback use the installer's running file hash. */
void netboot_sd_poll(void)
{
    if (!pending.next && pending.done == pending.limit)
        return;
    uint32_t start = microseconds();
    uint32_t packets = perf.packets, hashed = perf.overlap_hash;
    uint32_t ready = pending.next ? network_poll(pending.next) : 0;
    bool current = pending.done < pending.limit;
    if (pending.hash && (current || ready > pending.prefetched)) {
        uint32_t *offset = current ? &pending.done : &pending.prefetched;
        const uint8_t *data = current ? pending.data : pending.next;
        uint32_t count = (current ? pending.limit : ready) - *offset;
        if (count > 1024)
            count = 1024;
        hash_bytes(pending.hash, data + *offset, count);
        *offset += count;
        perf.overlap_hash += count;
    } else if (packets == perf.packets && hashed == perf.overlap_hash) {
        return; /* An idle poll is not useful work hidden by DMA. */
    }
    perf.overlap += microseconds() - start;
}

static void finish_hash(void)
{
    if (pending.done < pending.limit)
        hash_bytes(pending.hash, pending.data + pending.done, pending.limit - pending.done);
    pending = (HashWork){0};
}

/* Hash the previous buffer while ADMA reads the next one. With PIO the
 * same loop simply finishes all the work after the synchronous read. */
static bool verified(unsigned slot, const Artifact *a, uint32_t start)
{
    mbedtls_sha256_context hash;
    uint32_t began = microseconds();
    mbedtls_sha256_starts_ret(&hash, 0);
    unsigned index = 0;
    for (uint32_t offset = 0; offset < a->size; offset += TRANSFER_CAPACITY) {
        uint32_t count = a->size - offset;
        if (count > TRANSFER_CAPACITY)
            count = TRANSFER_CAPACITY;
        uint8_t *data = transfer_buffer(index);
        uint32_t t = microseconds();
        bool ok = card_read(start + offset / SECTOR, data, (count + SECTOR - 1) / SECTOR);
        perf.read += microseconds() - t;
        finish_hash();
        if (!ok || (!slot && !offset && (data[0] != 0x30 || data[1] != 0x82)))
            return false;
        network_service();
        perf.read_bytes += count;
        pending = (HashWork){.hash = &hash, .data = data, .limit = count};
        index ^= 1;
    }
    finish_hash();
    uint8_t digest[32];
    mbedtls_sha256_finish_ret(&hash, digest);
    perf.verify += microseconds() - began;
    perf.verified += a->size;
    return !memcmp(a->sha, digest, sizeof(digest));
}

static const char *transfer(unsigned slot, const Artifact *a, uint32_t start, Fetch source,
                            TransferProgress *progress)
{
    mbedtls_sha256_context hash;
    uint32_t size = progress ? progress->chunk : TRANSFER_CAPACITY;
    if (!size || size % SECTOR || size > TRANSFER_CAPACITY)
        return "invalid transfer size";
    unsigned index = 0;
    uint32_t hashed = 0;
    /* fetch() authenticates v3 chunks in SRAM before returning. The file
     * digest in the signed manifest is still checked over the entire SD
     * readback before READY, without a third pass over the payload. */
    bool chunk_auth = progress && progress->protocol == 3;
    if (!chunk_auth)
        mbedtls_sha256_starts_ret(&hash, 0);
    for (uint32_t offset = 0; offset < a->size; offset += size) {
        uint8_t *data = transfer_buffer(index);
        uint32_t count = a->size - offset;
        if (count > size)
            count = size;
        uint32_t blocks = (count + SECTOR - 1) / SECTOR;
        uint32_t lba = start + offset / SECTOR;
        if (!source(slot, offset, data, count))
            return "transfer failed";
        memset(data + count, 0, blocks * SECTOR - count);
        if (slot == 0 && !offset && (data[0] != 0x30 || data[1] != 0x82))
            return "invalid ROM image header";
        if (hashed > count)
            return "invalid prefetched length";
        /* Start ADMA immediately. Only the remainder left by the polling
         * loop (the whole chunk in PIO mode) needs a blocking hash. */
        if (!chunk_auth)
            pending = (HashWork){.hash = &hash, .data = data, .limit = count, .done = hashed};
        if (progress && offset + count < a->size)
            pending.next = transfer_buffer(index ^ 1);
        uint32_t t = microseconds();
        bool ok = card_write(lba, data, blocks);
        perf.write += microseconds() - t;
        hashed = pending.prefetched;
        if (!ok) {
            pending = (HashWork){0};
            return "SD write failed";
        }
        finish_hash();
        perf.written += count;
        if (progress)
            progress_written(progress, offset + count);
        index ^= 1;
    }
    if (!chunk_auth) {
        uint8_t digest[32];
        mbedtls_sha256_finish_ret(&hash, digest);
        if (memcmp(a->sha, digest, sizeof(digest)))
            return "source SHA-256 failed";
    }
    return NULL;
}

/* Re-check the small immutable boot chain, not writable filesystem images. */
static bool chain_ok(const Manifest *m)
{
    for (unsigned i = 0; i < 3; ++i) {
        if (m->part[i].size && !verified(i, &m->part[i], slots[i].start))
            return false;
    }
    return true;
}

bool installed_manifest(Manifest *image)
{
    Record r;
    if (!latest(&r) || r.state != READY)
        return false;
    *image = r.image;
    return true;
}

bool cached(Manifest *installed)
{
    return installed_manifest(installed) && chain_ok(installed);
}

/* Only the immediate handoff can consume this proof. A later cached boot
 * must hash the chain again, even when it names the same project. */
bool boot_verified(Manifest *image)
{
    bool fresh = just_verified;
    just_verified = false;
    return fresh && installed_manifest(image) && !memcmp(image->id, verified_id, 32);
}

/* PENDING can describe a mixture of old and new sectors. Never carry its
 * history into a later recovery, even if the interrupted target matches. */
static const Artifact *resident(const Record *r, unsigned slot)
{
    if (r->state != READY)
        return NULL;
    if (r->image.part[slot].size)
        return &r->image.part[slot];
    if (slot && r->cache_tag == RETAINED_V1 && r->retained[slot - 1].size)
        return &r->retained[slot - 1];
    return NULL;
}

bool install(const Manifest *target, Fetch fetch, bool force, TransferProgress *progress)
{
    Record old;
    just_verified = false;
    if (target->layout != DISK_ID) {
        update_log("incompatible SD layout; expected netboot V2");
        return false;
    }
    if (!fetch || !manifest_valid(target) || !latest(&old) || old.generation > UINT32_MAX - 2)
        return false;
    bool same = old.state == READY && !memcmp(old.image.id, target->id, 32);
    if (!force && same && chain_ok(target)) {
        memcpy(verified_id, target->id, 32);
        just_verified = true;
        update_log("Cached build matches");
        return true;
    }
    Record next = {.magic = "BYAI-rec", .generation = old.generation, .image = *target,
                   .cache_tag = RETAINED_V1};
    for (unsigned i = 1; i < SLOTS; ++i) {
        const Artifact *previous = resident(&old, i);
        if (!target->part[i].size && previous)
            next.retained[i - 1] = *previous;
    }
    if (!publish(&next, PENDING)) {
        update_log("cannot mark installation pending");
        return false;
    }
    const char *names[] = {"tiboot3.bin", "tispl.bin", "u-boot.img", "boot.img", "rootfs.ext4"};
    /* Finish the ROM entry point last. A matching committed filesystem is
     * a base-image match: keep runtime changes unless explicitly forced. */
    for (unsigned i = SLOTS; i-- > 0;) {
        const Artifact *part = &target->part[i];
        if (!part->size)
            continue;
        const Artifact *previous = resident(&old, i);
        if (!force && previous && !memcmp(part, previous, sizeof(*part))) {
            /* Revalidate an inactive boot FAT before reactivating it. Linux
             * modifies and grows P2, so its identity is always the seed. */
            if (i == 4 || (i == 3 && old.image.part[i].size) || verified(i, part, slots[i].start))
                continue;
        }
        if (progress)
            progress_begin(progress, target->name, names[i], part->size);
        else
            update_log(names[i]);
        const char *error = transfer(i, part, slots[i].start, fetch, progress);
        if (!error && !verified(i, part, slots[i].start))
            error = "SD readback SHA-256 failed";
        if (progress)
            progress_write(error ? " FAILED\r\n" : " OK\r\n");
        if (error) {
            update_log(error);
            return false;
        }
    }
    if (!publish(&next, READY)) {
        update_log("metadata commit failed");
        return false;
    }
    memcpy(verified_id, target->id, 32);
    just_verified = true;
    update_log("verified and committed");
    return true;
}

static bool local_fetch(unsigned slot, uint32_t offset, uint8_t *dest, uint32_t bytes)
{
    return slot == 0 && card_read(LOCAL_LBA + 1 + offset / SECTOR, dest, (bytes + SECTOR - 1) / SECTOR);
}

bool restore_local(void)
{
    Record recovery;
    if (!card_read(LOCAL_LBA, &recovery, 1) || !valid_record(&recovery) || recovery.state != READY)
        return false;
    for (unsigned i = 1; i < SLOTS; ++i)
        if (recovery.image.part[i].size)
            return false;
    /* A damaged recovery slot must not overwrite a good installation. */
    if (!verified(0, &recovery.image.part[0], LOCAL_LBA + 1))
        return false;
    return install(&recovery.image, local_fetch, true, NULL);
}
