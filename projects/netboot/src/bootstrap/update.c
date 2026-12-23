#include <stddef.h>
#include <string.h>
#include <mbedtls/sha256.h>
#include "ethernet.h"
#include "update.h"
#include "accelerator.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#endif

enum { PENDING = 0, READY = 1 };
typedef struct {
    char magic[8];
    uint32_t generation, state;
    union {
        Manifest image;
        struct {
            uint8_t legacy[LEGACY_SIZE];
            Artifact retained[SLOTS - 1];
        };
    };
    uint8_t preserved; /* Bits 4 and 5: untouched project volumes, including during recovery. */
    uint8_t reserved[23];
    uint8_t sha[32];
} Record;

_Static_assert(sizeof(Artifact) == 40 && offsetof(Manifest, part) == 48 &&
               offsetof(Manifest, id) + 32 == LEGACY_SIZE &&
               sizeof(Partition) == 8 && sizeof(Manifest) == 344 && sizeof(Record) == SECTOR &&
               offsetof(Record, sha) == 480, "wire format");
_Static_assert(0 < META0 && META0 < META1 && META1 < TISPL_LBA &&
               TISPL_LBA < UBOOT_LBA && UBOOT_LBA < RAW_LBA &&
               RAW_LBA < LOCAL_LBA && LOCAL_LBA + 1 + (LOCAL_LBA - RAW_LBA) <= SCRATCH_LBA &&
               SCRATCH_LBA + 2048 == FAT_LBA &&
               FAT_LBA < PROJECT_LBA && PROJECT_LBA < ROOT_LBA && ROOT_LBA < END_LBA,
               "overlapping SD regions");
_Static_assert(RAW_LBA * SECTOR == 0x400000, "ROM raw fallback address");

typedef struct { uint32_t start, end; } Range;
static const Range defaults[PROJECT_SLOTS] = SLOT_BOUNDS;
static Range slots[PROJECT_SLOTS];
static uint8_t mbr[SECTOR] __attribute__((aligned(128)));
static bool publishing_mbr;
_Static_assert(sizeof(perf.files) / sizeof(perf.files[0]) == PROJECT_SLOTS, "per-slot SD statistics");
static uint32_t card_blocks; /* Zero until the MBR and fixed P3 are validated. */
uint32_t card_capacity(void) { return card_blocks; }
static uint8_t buffer[SECTOR] __attribute__((aligned(128)));
/* Bank 1 is NOLOAD: initialize full ECC words before the first read.
 * Bank 0 remains available for TI's HSM staging. */
static uint64_t bulk[2][TRANSFER_CAPACITY / sizeof(uint64_t)]
    __attribute__((section(".bulk"), aligned(128)));
static uint8_t verified_id[32];
static bool just_verified;
static bool scratch_write;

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

/* Installation and diagnostics have disjoint write ranges. Compare against
 * remaining space so a request cannot wrap around the card. */
bool card_write_allowed(uint32_t lba, uint32_t blocks)
{
    if (!card_blocks || !blocks)
        return false;
    if (scratch_write) {
#ifdef NETBOOT_RTOS
        return blocks <= MAX_WRITE / SECTOR && lba >= SCRATCH_LBA && lba <= FAT_LBA - blocks;
#else
        return blocks == TRANSFER_CAPACITY / SECTOR && lba >= SCRATCH_LBA &&
               lba <= FAT_LBA - blocks && (lba - SCRATCH_LBA) % blocks == 0;
#endif
    }
    if (lba == META0 || lba == META1)
        return blocks == 1;
    if (!lba) return publishing_mbr && blocks == 1;
    for (unsigned i = 0; i < PROJECT_SLOTS; ++i) {
        if (lba >= slots[i].start && lba < slots[i].end)
            return blocks <= slots[i].end - lba;
    }
    return false;
}

enum { BLOCKS = TRANSFER_CAPACITY / SECTOR, PASSES = 16,
       SCRATCH_BYTES = (FAT_LBA - SCRATCH_LBA) * SECTOR };
_Static_assert((FAT_LBA - SCRATCH_LBA) % BLOCKS == 0, "scratch alignment");

static void pattern(void)
{
    uint32_t seed = 0x12345678U;
    for (unsigned i = 1; i < sizeof(bulk[0]) / sizeof(uint64_t); ++i) {
        seed = seed * 1664525U + 1013904223U;
        bulk[0][i] = (uint64_t)seed << 32 | ~seed;
    }
}

/* The template leaves this gap zeroed. Accept only blank blocks or the exact
 * pattern of an earlier run. This also protects cards updated in place. */
static bool check_scratch(uint8_t *passes)
{
    if (!card_blocks) return false;
    pattern();
    for (uint32_t lba = SCRATCH_LBA; lba < FAT_LBA; lba += BLOCKS) {
        if (!card_read(lba, bulk[1], BLOCKS))
            return false;
        uint32_t pass = (uint32_t)bulk[1][0];
        if (passes) *passes++ = pass;
        if (pass && pass <= PASSES) {
            bulk[0][0] = (uint64_t)lba << 32 | pass;
            if (!memcmp(bulk[0], bulk[1], TRANSFER_CAPACITY))
                continue;
        }
        for (unsigned i = 0; i < sizeof(bulk[1]) / sizeof(uint64_t); ++i)
            if (bulk[1][i]) {
                report_log('E', "unrecognized SD scratch data; refusing write test");
                return false;
            }
    }
    return true;
}

bool sd_write_benchmark(void)
{
    if (!check_scratch(NULL)) return false;
    uint64_t start = microseconds();
    for (unsigned pass = 1; pass <= PASSES; ++pass) {
        for (uint32_t lba = SCRATCH_LBA; lba < FAT_LBA; lba += BLOCKS) {
            bulk[0][0] = (uint64_t)lba << 32 | pass;
            scratch_write = true;
            bool ok = card_write(lba, bulk[0], BLOCKS);
            scratch_write = false;
            if (!ok)
                return false;
        }
    }
    uint64_t elapsed = microseconds() - start;
    for (uint32_t lba = SCRATCH_LBA; lba < FAT_LBA; lba += BLOCKS) {
        bulk[0][0] = (uint64_t)lba << 32 | PASSES;
        if (!card_read(lba, bulk[1], BLOCKS) || memcmp(bulk[0], bulk[1], TRANSFER_CAPACITY))
            return false;
    }
    report_begin("SD write test (16 passes over 1 MiB; final readback passed)");
    report_rate("128 KiB writes", PASSES * (FAT_LBA - SCRATCH_LBA) * SECTOR, elapsed);
    report_end();
    return true;
}

#ifdef NETBOOT_RTOS
/* At least eight 1 KiB packets per negotiated window. Save the authenticated
 * digests of the last window written to each scratch position. */
static uint8_t scratchProof[SCRATCH_BYTES / 8192][32];

void scratch_proof(const Window *w, uint32_t pos)
{
    memcpy(scratchProof[pos / 8192], w->digest, 32);
}

bool scratch_benchmark(unsigned slot, uint64_t size, unsigned chunk)
{
    uint8_t passes[SCRATCH_BYTES / TRANSFER_CAPACITY];
    if (chunk < 8192 || chunk > PIPE_BYTES || !check_scratch(passes)) return false;
    /* Stop on a proof boundary unless the file itself ends earlier. */
    unsigned span = SCRATCH_BYTES / chunk * chunk;
    if (size > SCRATCH_BYTES) size = perf.scratch == 2 ? size / chunk * chunk : span;
    unsigned retained = size > SCRATCH_BYTES ? span : size;
    scratch_write = true;
    bool ok = pipeline_run(slot, size, chunk, SCRATCH_LBA, NULL);
    scratch_write = false;
    if (hw.quarantined) return false;
    uint64_t start = microseconds();
    for (uint32_t pos = 0; ok && pos < retained; pos += chunk) {
        uint32_t n = retained - pos < chunk ? retained - pos : chunk;
        uint8_t digest[32];
        uint64_t t = microseconds();
        ok = card_read(SCRATCH_LBA + pos / SECTOR, bulk[0], (n + SECTOR - 1) / SECTOR);
        perf.read += microseconds() - t;
        if (!ok) break;
        perf.read_bytes += n;
        uint32_t cycles = stamp();
        ok = !mbedtls_sha256_ret((uint8_t *)bulk[0], n, digest, 0) &&
             !memcmp(digest, scratchProof[pos / 8192], 32);
        charge(&perf.hash, cycles);
        if (ok) perf.verified += n;
    }
    perf.verify = microseconds() - start;
    /* Restore the recognized scratch contents outside the timed run. */
    for (unsigned i = 0; i < sizeof(passes) && i * TRANSFER_CAPACITY < perf.written; ++i) {
        uint32_t lba = SCRATCH_LBA + i * BLOCKS;
        if (passes[i]) {
            pattern();
            bulk[0][0] = (uint64_t)lba << 32 | passes[i];
        } else {
            memset(bulk[0], 0, TRANSFER_CAPACITY);
        }
        scratch_write = true;
        bool restored = card_write(lba, bulk[0], BLOCKS);
        scratch_write = false;
        if (!restored || !card_read(lba, bulk[1], BLOCKS) || memcmp(bulk[0], bulk[1], TRANSFER_CAPACITY)) {
            report_log('E', "SD scratch restoration failed");
            return false;
        }
    }
    return ok;
}
#endif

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

static uint8_t *entry(uint8_t *sector, unsigned i)
{
    return sector + 446 + (i == 2 ? 3 : i) * 16;
}

static bool valid_type(unsigned i, unsigned type)
{
    return type == 0x0c || (i && (type == 0x83 || type == 0xda));
}

/* A pending installation may describe a layout not yet in the MBR. */
static bool installed_ranges(uint32_t blocks)
{
    uint32_t cursor = PROJECT_LBA;
    memcpy(slots, defaults, sizeof(slots));
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *p = entry(mbr,i);
        uint32_t start = le32(p+8), size = le32(p+12);
        if (!p[4]) {
            if (!i || memcmp(p,(uint8_t[16]){0},16)) return false;
            slots[3+i] = (Range){0};
            continue;
        }
        if (p[0] || !valid_type(i,p[4]) || start != cursor || !size || size > blocks-cursor)
            return false;
        cursor += size;
        slots[3+i] = (Range){start,cursor};
    }
    return true;
}

bool layout_ok(uint32_t blocks)
{
    card_blocks = 0;
    just_verified = false;
    publishing_mbr = false;
    if (blocks < END_LBA || !card_read(0, mbr, 1) ||
        le32(mbr + 440) != DISK_ID || mbr[510] != 0x55 || mbr[511] != 0xaa)
        return false;
    const uint8_t *updater = mbr+478;
    if (updater[0] != 0x80 || updater[4] != 0x0e || le32(updater+8) != FAT_LBA ||
        le32(updater+12) != UPDATER_SECTORS || !installed_ranges(blocks)) return false;
    /* Only P3 must be intact. P1/P2 may contain an interrupted installation. */
    if (!card_read(FAT_LBA, buffer, 1) || buffer[510] != 0x55 || buffer[511] != 0xaa ||
        buffer[11] != 0 || buffer[12] != 2 || le32(buffer + 28) != FAT_LBA ||
        le32(buffer + 32) != UPDATER_SECTORS || memcmp(buffer + 43, "NETBOOT    FAT16   ", 19))
        return false;
    card_blocks = blocks;
    return true;
}

static bool resolve(const Manifest *m, uint32_t blocks, Range *ranges)
{
    memcpy(ranges, defaults, sizeof(defaults));
    ranges[4].end = blocks;
    if (!custom_layout(m)) return true;
    if (!!m->part[1].size != !!m->part[2].size ||
        (m->part[1].size && m->custom.partitions[1].type != 0x83)) return false;
    uint32_t cursor = PROJECT_LBA;
    for (unsigned i = 0; i < 3; ++i) {
        const Partition *p = &m->custom.partitions[i];
        const Artifact *a = artifact(m,i+3);
        ranges[i+3] = (Range){0};
        if (p->reserved || p->preserve > 1) return false;
        if (!p->type) {
            if (!i || p->sectors || p->preserve || a->size) return false;
            continue;
        }
        uint32_t size = p->sectors ? p->sectors : blocks-cursor;
        if (!valid_type(i,p->type) || !size || size > blocks-cursor ||
            (p->type == 0x0c && (size < 64U*2048U || a->size < 1024U*SECTOR)) ||
            (p->type == 0x83 && a->size < 4U*SECTOR) ||
            (!i && p->preserve) || !a->size || a->size % SECTOR) return false;
        ranges[i+3] = (Range){cursor,cursor+size};
        cursor += size;
    }
    return true;
}

static uint8_t partition_type(const Manifest *m, unsigned i)
{
    if (custom_layout(m)) return m->custom.partitions[i].type;
    return i == 0 ? 0x0c : i == 1 ? 0x83 : 0;
}

static bool matches_table(const Manifest *m)
{
    if (!custom_layout(m) && !m->part[3].size && !m->part[4].size) return true;
    Range ranges[PROJECT_SLOTS];
    if (!resolve(m,card_blocks,ranges)) return false;
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *p = entry(mbr,i);
        Range r = ranges[3+i];
        if (p[4] != partition_type(m,i) || le32(p+8) != r.start || le32(p+12) != r.end-r.start)
            return false;
    }
    return true;
}

/* Retain the ROM code, disk ID, active P3 and signature byte for byte. */
static bool commit_table(const Manifest *m)
{
    if (matches_table(m)) return true;
    if (!card_read(0,buffer,1) || memcmp(buffer,mbr,SECTOR)) return false;
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *p = entry(buffer,i);
        Range r = slots[3+i];
        memset(p,0,16);
        if (!r.end) continue;
        p[4] = partition_type(m,i);
        p[1] = p[5] = 0xfe;
        p[2] = p[3] = p[6] = p[7] = 0xff; /* LBA addressing */
        uint32_t size = r.end-r.start;
        memcpy(p+8,&r.start,4);
        memcpy(p+12,&size,4);
    }
    publishing_mbr = true;
    bool ok = card_write(0,buffer,1);
    publishing_mbr = false;
    if (!ok || !card_read(0,mbr,1) || memcmp(mbr,buffer,SECTOR)) {
        card_blocks = 0;
        return false;
    }
    return true;
}

bool manifest_valid(const Manifest *m)
{
#ifdef NETBOOT_RX_LAB
    /* Bound the synthetic sample without probing or provisioning a card. */
    const uint32_t limit = ROOT_LBA + (1024U << 20) / SECTOR;
#else
    const uint32_t limit = card_blocks;
#endif
    if (!limit || memcmp(m->magic, custom_layout(m) ? "BYAI-v06" : "BYAI-v04", 8) ||
        m->layout != DISK_ID || m->reserved || !m->name[0] ||
        m->name[31] || m->part[0].size < SECTOR ||
        !hash_matches(m, manifest_size(m)-32, manifest_id(m)))
        return false;
    Range ranges[PROJECT_SLOTS];
    if (!resolve(m,limit,ranges)) return false;
    for (unsigned i = 0; i < slot_count(m); i++) {
        if (artifact(m,i)->size > (uint64_t)(ranges[i].end - ranges[i].start) * SECTOR)
            return false;
    }
    return true;
}

static bool valid_record(const Record *r)
{
    return !memcmp(r->magic, custom_layout(&r->image) ? "BYAI-r06" : "BYAI-r04", 8) && r->state <= READY &&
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

/* Receive the next chunk during writes; hash the previous buffer during reads. */
typedef struct {
    mbedtls_sha256_context *hash;
    const uint8_t *data, *next;
    uint32_t limit, done;
} HashWork;
static HashWork pending;

static void hash_bytes(mbedtls_sha256_context *hash, const uint8_t *data, uint32_t count)
{
    uint32_t start = stamp();
    mbedtls_sha256_update_ret(hash, data, count);
    charge(&perf.hash, start);
}

/* Bound each polling slice to one frame and one KiB of SHA. */
void netboot_sd_poll(void)
{
    if (!pending.next && pending.done == pending.limit)
        return;
    uint32_t start = stamp();
    uint32_t packets = perf.packets;
    uint64_t hashed = perf.overlap_hash;
    if (pending.next)
        network_poll(pending.next);
    if (pending.done < pending.limit) {
        uint32_t count = pending.limit - pending.done;
        if (count > 1024)
            count = 1024;
        hash_bytes(pending.hash, pending.data + pending.done, count);
        pending.done += count;
        perf.overlap_hash += count;
    } else if (packets == perf.packets && hashed == perf.overlap_hash) {
        return; /* An idle poll is not useful work hidden by DMA. */
    }
    charge(&perf.overlap, start);
}

static void finish_hash(void)
{
    if (pending.done < pending.limit)
        hash_bytes(pending.hash, pending.data + pending.done, pending.limit - pending.done);
    pending = (HashWork){0};
}

/* The previous SHA request remains in flight while MMC1 fills the other
 * buffer. Always collect it, even if card_read failed. Only a cleanly
 * drained accelerator failure may retry the entire readback in software. */
typedef enum { READBACK_FAILED, READBACK_OK, RETRY_SOFTWARE } Readback;

static Readback hardware_readback(unsigned slot, const Artifact *a, uint32_t start,
                                  TransferProgress *progress, uint8_t digest[32])
{
#ifdef NETBOOT_RTOS
    /* A file that fits in DDR needs no fragment context. Read sector
     * padding into the buffer, but hash exactly the manifest byte count. */
    if (readback_whole(a->size)) {
        uint8_t *data = readbackBuffer(0);
        uint32_t bytes = (uint32_t)a->size;
        for (uint32_t pos = 0; pos < bytes; pos += MAX_WRITE) {
            uint32_t count = bytes - pos > MAX_WRITE ? MAX_WRITE : bytes - pos;
            uint64_t t = microseconds();
            bool read = card_read(start + pos / SECTOR, data + pos, (count + SECTOR - 1) / SECTOR);
            perf.read += microseconds() - t;
            if (!read || (!slot && !pos && (data[0] != 0x30 || data[1] != 0x82)))
                return READBACK_FAILED;
            perf.read_bytes += count;
            network_service();
        }
        return readback_digest(bytes, digest) ? READBACK_OK : RETRY_SOFTWARE;
    }
#endif
    unsigned index = 0;
    for (uint64_t offset = 0; offset < a->size; ) {
        uint64_t left = a->size - offset;
#ifdef NETBOOT_RTOS
        /* Amortize CMD18/STOP over 3.5 MiB. Near EOF shrink by a third
         * per read so the last hash adds only a short wait. Keep all
         * non-final reads sector aligned and the last above 255 bytes. */
        uint32_t count = STREAM_CHUNK;
        if (left <= 512 * 1024)
            count = (uint32_t)left;
        else if (left < 3 * STREAM_CHUNK)
            count = (uint32_t)left / (3 * SECTOR) * SECTOR;
        uint8_t *data = streamBuffer(index);
#else
        uint32_t count = left > TRANSFER_CAPACITY ? TRANSFER_CAPACITY : (uint32_t)left;
        /* Avoid the 240..255 byte RX routing gap without padding the
         * message: leave one extra whole sector for the final packet. */
        if (left >= TRANSFER_CAPACITY + 240 && left < TRANSFER_CAPACITY + 256)
            count -= SECTOR;
        uint8_t *data = transfer_buffer(index);
#endif
        uint64_t t = microseconds();
        bool read = card_read(start + (uint32_t)(offset / SECTOR), data, (count + SECTOR - 1) / SECTOR);
        perf.read += microseconds() - t;
        if (read)
            perf.read_bytes += count;
        bool collected = !offset || readback_collect(digest);
        if (!read || (!slot && !offset && (data[0] != 0x30 || data[1] != 0x82))) {
            readback_disable();
            return READBACK_FAILED;
        }
        if (!collected || !readback_submit(data, a->size, count, !offset))
            return RETRY_SOFTWARE;
        if (offset)
            progress_advance(progress, offset);
        network_service();
        offset += count;
        index ^= 1;
    }
    return readback_collect(digest) ? READBACK_OK : RETRY_SOFTWARE;
}

/* Hash the previous buffer while ADMA reads the next one. With PIO the
 * same loop simply finishes all the work after the synchronous read. */
static bool verified(unsigned slot, const Artifact *a, uint32_t start, TransferProgress *progress)
{
    mbedtls_sha256_context hash;
    bool hardware = progress && accelerate_readback(a->size);
    if (progress)
        progress_verifying(progress, hardware);
    uint64_t began = microseconds();
    uint8_t digest[32];
    /* Cached boot, local recovery and retained slots stay independent of
     * accelerator configuration and the network session. */
    if (hardware) {
        Readback result = hardware_readback(slot, a, start, progress, digest);
        /* A completed mismatching digest is a verification failure. */
        if (result == READBACK_OK && memcmp(a->sha, digest, sizeof(digest)))
            result = READBACK_FAILED;
        if (result == READBACK_OK) {
            ++perf.hw_files;
            perf.hw_verified += a->size;
            perf.verify += microseconds() - began;
            perf.verified += a->size;
            progress_advance(progress, a->size);
            return true;
        }
        readback_disable();
        if (result == READBACK_FAILED || hw.quarantined)
            return false;
        ++perf.fallbacks;
        progress_write("\r\n@WARN Restarting complete SD verification in software\r\n");
        progress_verifying(progress, false);
    }
    mbedtls_sha256_starts_ret(&hash, 0);
    unsigned index = 0;
    unsigned stride = TRANSFER_CAPACITY;
#ifdef NETBOOT_RTOS
    if (progress) stride = MAX_WRITE;
#endif
    for (uint64_t offset = 0; offset < a->size; offset += stride) {
        uint64_t left = a->size - offset;
        uint32_t count = left > stride ? stride : (uint32_t)left;
        uint8_t *data = transfer_buffer(index);
#ifdef NETBOOT_RTOS
        if (progress) data = readbackBuffer(index);
#endif
        uint64_t t = microseconds();
        bool ok = card_read(start + (uint32_t)(offset / SECTOR), data, (count + SECTOR - 1) / SECTOR);
        perf.read += microseconds() - t;
        finish_hash();
        /* The preceding buffer is hashed; this one is still pending. */
        if (progress && offset)
            progress_advance(progress, offset);
        if (!ok || (!slot && !offset && (data[0] != 0x30 || data[1] != 0x82)))
            return false;
        network_service();
        perf.read_bytes += count;
        pending = (HashWork){.hash = &hash, .data = data, .limit = count};
        index ^= 1;
    }
    finish_hash();
    mbedtls_sha256_finish_ret(&hash, digest);
    perf.verify += microseconds() - began;
    perf.verified += a->size;
    if (progress)
        progress_advance(progress, a->size);
    return !memcmp(a->sha, digest, sizeof(digest));
}

#ifdef NETBOOT_RTOS
/* Compare two reads of the same P2 sectors, independent of which project
 * is installed. The reference pass does not use the streaming buffers. */
bool sd_verify_benchmark(void)
{
    uint64_t size = (uint64_t)sampleMiB << 20;
    const uint8_t *p2 = entry(mbr,1);
    uint32_t start = le32(p2+8);
    if (hw.quarantined || !size || !card_blocks || !p2[4] ||
        size > (uint64_t)le32(p2+12) * SECTOR) {
        report_log('E', "Cannot read this sample from P2");
        return false;
    }
    report_begin("Read-only SD verification");
    bool ok = accelerator_open();
    if (ok) report_log('I', "First %u MiB of P2; computing mbedTLS reference", sampleMiB);
    report_end();

    Artifact file = {.size = size};
    TransferProgress progress = {.size = size};
    mbedtls_sha256_context ref;
    mbedtls_sha256_init(&ref);
    ok = ok && !mbedtls_sha256_starts_ret(&ref, 0);
    for (uint64_t pos = 0; ok && pos < size; pos += MAX_WRITE) {
        uint8_t *data = readbackBuffer(0);
        ok = card_read(start + (uint32_t)(pos / SECTOR), data, MAX_WRITE / SECTOR) &&
             !mbedtls_sha256_update_ret(&ref, data, MAX_WRITE);
    }
    ok = ok && !mbedtls_sha256_finish_ret(&ref, file.sha);
    mbedtls_sha256_free(&ref);
    memset(&perf, 0, sizeof(perf));
    if (ok) {
        ok = verified(SLOTS - 1, &file, start, &progress);
        progress_write(ok ? " OK\r\n" : " FAILED\r\n");
    }
    accelerator_close();
    report_begin("SD read through SHA-256 comparison");
    if (ok) {
        report_rate(perf.hw_files ? "SA3UL" : "Software", size, perf.verify);
        if (perf.fallbacks) report_log('W', "Retried in software");
    } else {
        report_log('E', "SD verification benchmark failed");
    }
    report_end();
    return ok;
}
#endif

static const char *transfer(unsigned slot, const Artifact *a, Fetch source,
                            TransferProgress *progress)
{
    uint32_t size = progress ? progress->chunk : TRANSFER_CAPACITY;
    if (!size || size % SECTOR || size > TRANSFER_CAPACITY)
        return "invalid transfer size";
#ifdef NETBOOT_RTOS
    if (progress)
        return pipeline_run(slot, a->size, size, slots[slot].start, progress) ?
               NULL : "pipeline transfer failed";
#endif
    unsigned index = 0;
    /* Network chunks are authenticated before fetch returns; local recovery
     * is verified before installation. Both paths verify full SD readback. */
    for (uint64_t offset = 0; offset < a->size; offset += size) {
        uint8_t *data = transfer_buffer(index);
        uint64_t left = a->size - offset;
        uint32_t count = left > size ? size : (uint32_t)left;
        uint32_t blocks = (count + SECTOR - 1) / SECTOR;
        uint32_t lba = slots[slot].start + (uint32_t)(offset / SECTOR);
        if (!source(slot, offset, data, count))
            return "transfer failed";
        memset(data + count, 0, blocks * SECTOR - count);
        if (slot == 0 && !offset && (data[0] != 0x30 || data[1] != 0x82))
            return "invalid ROM image header";
        if (progress && offset + count < a->size)
            pending.next = transfer_buffer(index ^ 1);
        uint64_t t = microseconds();
        bool ok = card_write(lba, data, blocks);
        uint64_t usec = microseconds() - t;
        pending.next = NULL;
        if (!ok)
            return "SD write failed";
        /* Measure only successful payload writes, including sector padding
         * and work overlapped with ADMA. Exclude the journal and readback. */
        WriteStats *stats = &perf.files[slot];
        stats->bytes += blocks * SECTOR;
        stats->usec += usec;
        ++stats->calls;
        if (usec > stats->longest)
            stats->longest = usec;
        if (usec >= 10000)
            ++stats->stalls;
        perf.write += usec;
        perf.written += count;
        if (progress)
            progress_advance(progress, offset + count);
        index ^= 1;
    }
    return NULL;
}

/* Re-check the small immutable boot chain, not writable filesystem images. */
static bool chain_ok(const Manifest *m)
{
    for (unsigned i = 0; i < 3; ++i) {
        if (m->part[i].size && !verified(i, &m->part[i], slots[i].start, NULL))
            return false;
    }
    return true;
}

bool installed_manifest(Manifest *image)
{
    Record r;
    if (!latest(&r) || r.state != READY || !matches_table(&r.image))
        return false;
    memcpy(image,&r.image,manifest_size(&r.image));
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
    return fresh && installed_manifest(image) && !memcmp(manifest_id(image), verified_id, 32);
}

/* PENDING can describe a mixture of old and new sectors. Never carry its
 * history into a later recovery, even if the interrupted target matches. */
static const Artifact *resident(const Record *r, unsigned slot)
{
    if (r->state != READY || custom_layout(&r->image))
        return NULL;
    if (r->image.part[slot].size)
        return &r->image.part[slot];
    if (slot && r->retained[slot - 1].size)
        return &r->retained[slot - 1];
    return NULL;
}

static bool loader_only(const Manifest *m)
{
    return !custom_layout(m) && !m->part[1].size && !m->part[2].size &&
           !m->part[3].size && !m->part[4].size;
}

/* Loader-only recovery leaves the MBR and all project volumes in place.
 * In the legacy record the unused retained P2 digest can hold the owner's
 * 32-byte name. Its zero size prevents it being used as a cached artifact. */
static void retain_owner(Record *next, const Record *old)
{
    if (custom_layout(&old->image)) {
        if (old->state == READY) {
            if (!matches_table(&old->image)) return;
            for (unsigned i = 4; i < PROJECT_SLOTS; ++i)
                if (old->image.custom.partitions[i-3].preserve)
                    next->preserved |= 1U<<i;
        } else {
            next->preserved = old->preserved;
        }
        if (next->preserved)
            memcpy(next->retained[3].sha,old->image.name,32);
    } else if (loader_only(&old->image) && old->preserved && !old->retained[3].size) {
        next->preserved = old->preserved;
        memcpy(next->retained[3].sha,old->retained[3].sha,32);
    }
}

static bool compatible_partition(const Record *old, const Manifest *m, unsigned i)
{
    const Partition *p = &m->custom.partitions[i-3];
    const uint8_t *actual = entry(mbr,i-3);
    if (actual[4] != p->type || le32(actual+8) != slots[i].start ||
        le32(actual+12) != slots[i].end-slots[i].start) return false;
    if (!custom_layout(&old->image))
        return p->preserve && loader_only(&old->image) && !old->retained[3].size &&
               (old->preserved & (1U<<i)) && !memcmp(old->retained[3].sha,m->name,32);
    if (memcmp(old->image.name,m->name,sizeof(m->name))) return false;
    Range previous[PROJECT_SLOTS];
    if (!resolve(&old->image,card_blocks,previous)) return false;
    const Partition *q = &old->image.custom.partitions[i-3];
    return q->type == p->type && q->preserve == p->preserve &&
           previous[i].start == slots[i].start && previous[i].end == slots[i].end;
}

/* Validate the filesystem's own bounds before exposing it in the MBR.
 * A preserved ext4 volume may have grown beyond its original seed. */
static bool volume_matches(const Manifest *m, unsigned slot, bool preserved)
{
    Range r = slots[slot];
    uint32_t sectors = r.end-r.start;
    uint32_t supplied = preserved ? sectors : (uint32_t)(artifact(m,slot)->size / SECTOR);
    uint8_t type = partition_type(m,slot-3);
    if (type == 0x83) {
        if (!card_read(r.start+2,buffer,1) || buffer[56] != 0x53 || buffer[57] != 0xef)
            return false;
        uint32_t blocks = le32(buffer+4), shift = le32(buffer+24);
        return blocks && shift <= 6 && blocks <= supplied >> (shift+1) &&
               (!(le32(buffer+96) & 0x80) || !le32(buffer+336));
    }
    if (type != 0x0c) return true;
    if (!card_read(r.start,buffer,1) || buffer[510] != 0x55 || buffer[511] != 0xaa ||
        buffer[11] || buffer[12] != 2 || buffer[16] != 2 || le32(buffer+28) != r.start ||
        le32(buffer+32) != sectors || memcmp(buffer+82,"FAT32   ",8)) return false;
    uint32_t cluster = buffer[13], reserved = buffer[14] | (buffer[15]<<8);
    uint32_t fat = le32(buffer+36);
    if (!cluster || (cluster & (cluster-1)) || !reserved || reserved >= supplied ||
        !fat || fat > (supplied-reserved-1)/2) return false;
    uint32_t clusters = (sectors-reserved-2*fat)/cluster;
    return clusters >= 65525 && clusters < 0x0ffffff0 && (clusters+129)/128 <= fat;
}

bool install(const Manifest *target, Fetch fetch, bool force, TransferProgress *progress)
{
    Record old;
    just_verified = false;
    if (target->layout != DISK_ID) {
        report_log('E', "incompatible SD layout; expected netboot V2");
        return false;
    }
#ifdef NETBOOT_RTOS
    if (!fetch && !progress)
        return false;
#else
    if (!fetch)
        return false;
#endif
    if (!manifest_valid(target) || !latest(&old) || old.generation > UINT32_MAX - 2)
        return false;
    bool custom = custom_layout(target);
    bool same = old.state == READY && matches_table(target) &&
                !memcmp(manifest_id(&old.image), manifest_id(target), 32);
    if (!force && same && chain_ok(target)) {
        memcpy(verified_id, manifest_id(target), 32);
        just_verified = true;
        report_log('I', "Cached build matches");
        return true;
    }
    Record next = {.magic = "BYAI-r04", .generation = old.generation};
    memcpy(&next.image,target,manifest_size(target));
    if (custom) next.magic[7] = '6';
    for (unsigned i = 1; !custom && i < SLOTS; ++i) {
        const Artifact *previous = resident(&old, i);
        if (!target->part[i].size && previous)
            next.retained[i - 1] = *previous;
    }
    if (loader_only(target)) retain_owner(&next,&old);
    /* The only copies trusted across an interrupted v6 update are
     * preserved partitions that the pending transaction never writes. */
    if (loader_only(target)) {
        if (!installed_ranges(card_blocks)) return false;
    } else if (!resolve(target,card_blocks,slots)) return false;
    for (unsigned i = 4; custom && !force && i < PROJECT_SLOTS; ++i) {
        if (target->custom.partitions[i-3].preserve && compatible_partition(&old,target,i) &&
            (old.state == READY || (old.preserved & (1U<<i))))
            next.preserved |= 1U<<i;
    }
    if (!publish(&next, PENDING)) {
        report_log('E', "cannot mark installation pending");
        return false;
    }
    const char *names[] = {"tiboot3.bin", "tispl.bin", "u-boot.img", "boot.img", "rootfs.ext4", "p4.img"};
    if (custom && !target->part[1].size && !target->part[2].size)
        names[4] = "data.img";
    /* A supplied P2 always supersedes the previous owner's seed (including
     * a retained Linux root). Omitted slots survive loader-only recovery.
     * Finish the ROM entry point last. */
    for (unsigned i = slot_count(target); i-- > 0;) {
        const Artifact *part = artifact(target,i);
        if (!part->size)
            continue;
        if (custom && (next.preserved & (1U<<i))) continue;
        const Artifact *previous = NULL;
        if (custom) {
            if (old.state == READY && (i < 3 || compatible_partition(&old,target,i)))
                previous = artifact(&old.image,i);
        } else previous = resident(&old, i);
        if (!force && previous && !memcmp(part, previous, sizeof(*part))) {
            /* Revalidate an inactive boot FAT before reactivating it. P2
             * can change at runtime, so its identity is always the seed. */
            if ((!custom && (i == 4 || (i == 3 && old.image.part[i].size))) ||
                verified(i, part, slots[i].start, NULL))
                continue;
        }
        if (progress)
            progress_begin(progress, target->name, names[i], part->size);
        else
            report_log('I', "Restoring %s", names[i]);
        const char *error = transfer(i, part, fetch, progress);
        if (!error && !verified(i, part, slots[i].start, progress))
            error = "SD readback SHA-256 failed";
        if (progress)
            progress_write(error ? " FAILED\r\n" : " OK\r\n");
        if (error) {
            report_log('E', "%s", error);
            return false;
        }
    }
    for (unsigned i = 3; custom && i < PROJECT_SLOTS; ++i) {
        if (!volume_matches(target,i,next.preserved & (1U<<i))) {
            report_log('E', "Project filesystem geometry mismatch");
            return false;
        }
    }
    if (!commit_table(target)) {
        report_log('E', "project partition table commit failed");
        return false;
    }
    if (!publish(&next, READY)) {
        report_log('E', "metadata commit failed");
        return false;
    }
    memcpy(verified_id, manifest_id(target), 32);
    just_verified = true;
    report_log('I', "Update verified and committed");
    return true;
}

static bool local_fetch(unsigned slot, uint64_t offset, uint8_t *dest, uint32_t bytes)
{
    return slot == 0 && card_read(LOCAL_LBA + 1 + (uint32_t)(offset / SECTOR), dest, (bytes + SECTOR - 1) / SECTOR);
}

bool restore_local(void)
{
    Record recovery;
    if (!card_read(LOCAL_LBA, &recovery, 1) || !valid_record(&recovery) || recovery.state != READY)
        return false;
    if (custom_layout(&recovery.image)) return false;
    for (unsigned i = 1; i < SLOTS; ++i)
        if (recovery.image.part[i].size)
            return false;
    /* A damaged recovery slot must not overwrite a good installation. */
    if (!verified(0, &recovery.image.part[0], LOCAL_LBA + 1, NULL))
        return false;
    return install(&recovery.image, local_fetch, true, NULL);
}
