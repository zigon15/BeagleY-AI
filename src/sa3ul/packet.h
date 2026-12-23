#pragma once

#include <stddef.h>
#include <string.h>
#include "sa3ul.h"

/* J722S MAIN PKTDMA SAUL TX0, RX0/1. Both egress threads
 * use the flow specified in the TX descriptor. See TI mcupsdk-core-k3
 * source/security/crypto/sa3ul/sa3ul.c (SA3UL_pushBuffer). */
enum { TX_RING = 83, RX_FLOW = SA3UL_RX_FLOW, RX_RING = 99 + RX_FLOW,
       BULK_FLOW = RX_FLOW + 1, BULK_RING = 99 + BULK_FLOW, DEFAULT_FLOW = 0x3fff };
/* TI Linux 6.12 sa2ul.c:sa_init_sc, sa_prepare_tx_desc and
 * k3-udma-common.c:udma_prep_slave_sg_pkt. */
enum {
    EVICT_ONLY = 1, DEFAULT_DEST = 2, LINUX_ATTRIBUTES = 4, DEFAULT_ROUTE = 8,
    LINUX_SINGLE = EVICT_ONLY | DEFAULT_DEST | LINUX_ATTRIBUTES
};
typedef struct {
    uint32_t info, flow, ret, tags;
    uint64_t next, address;
    uint32_t length, capacity;
    uint64_t original;
    uint32_t timestamp, control, context, status;
    uint32_t ps[16];
} Packet;
_Static_assert(sizeof(Packet) == 128 && offsetof(Packet, ps) == 64, "CPPI5 host layout");

/* TI MCU+ SA3UL uses a 64-byte header and a 160-byte authentication
 * context. TI Linux sa2ul.c:sa_sha_setup also reserves a 128-byte cipher
 * context before authentication. Pad both to whole 128-byte cache lines. */
typedef enum { CURRENT, MCU_PLUS, LINUX_SHA } Layout;
typedef struct { uint32_t word[96]; } Context;
enum { EGRESS = 20, AUTH_P1 = 4, SHA256_CONTROL = 0x54 };

static inline unsigned authIndex(Layout layout)
{
    return layout == LINUX_SHA ? 48U : 16U;
}

static inline ReadState classifyRead(uint32_t value, bool aborted, bool credential)
{
    if (aborted)
        return REG_ABORT;
    if (value == UINT32_MAX)
        return REG_ALL_ONES;
    /* J722S DMASS0_PKTDMA_CRED reserves 30:27 and 15:0. Zero is legal. */
    if (credential && (value & 0x7800ffffU))
        return REG_RESERVED;
    return REG_OK;
}

/* SCCTL2 uses the same PRIVID position as PKTDMA CRED, but PRIV is at
 * bits 9:8. Only accept a specific, nonsecure identity on this channel. */
static inline bool contextAttributes(uint32_t cred, uint32_t *attributes)
{
    if ((cred & (1U << 26)) || ((cred >> 16) & 255U) == 0xc3U)
        return false;
    *attributes = (cred & 0xff0000U) | ((cred >> 16) & 0x300U);
    return true;
}

static inline void configureContext(Context *sc, uint64_t total, uint32_t attributes,
                                    unsigned id, Layout layout)
{
    uint64_t bits = total * 8;
    memset(sc, 0, sizeof(*sc));
    sc->word[2] = attributes;
    if (layout == LINUX_SHA) {
        /* TI Linux 6.12 sa_init_sc: owner=0x80, fetch=0x6d, memcpy a
         * little-endian u16 ID, then reverse bytes within each 16-byte
         * group. sa_set_sc_auth leaves length to the command label. */
        sc->word[3] = 0x806d0000U | __builtin_bswap16((uint16_t)id);
        sc->word[51] = SHA256_CONTROL << 16;
        return;
    }
    /* TI MCU+ SA3UL_contextAlloc leaves SCCTL1's ID field zero.
     * The original experiment also puts the TX ID in that field. */
    sc->word[3] = 0xc0910000U | (layout == CURRENT ? id : 0U);
    sc->word[19] = (EGRESS << 24) | (SHA256_CONTROL << 16);
    sc->word[17] = bits >> 32;
    sc->word[16] = (uint32_t)bits;
}

static inline void preparePacket(Packet *tx, Packet *rx, Context *sc, unsigned id,
                                 uint64_t total, uint32_t bytes, bool final, unsigned options,
                                 StreamMode mode, bool first)
{
    const uint32_t host = 1U << 30, extended = 1U << 29;
    const uint32_t command = 1U << 24, destination = 1U << 30;
    /* TI sets both FRAGMENT and BYP_CMD_LBL_LEN on non-final packets.
     * The TX0 group accepts this combination; TX1 returned E/P=3/3.
     * Without bit 19 the final packet can return only its own digest.
     * No variant changes packet security or relaxes completion checks. */
    const uint32_t fragment = (mode == STREAM_CONTEXT_LENGTH ? 0 : 1U << 19) |
                              (mode == STREAM_FRAGMENT ? 0 : 1U << 31);
    const uint32_t teardown = (1U << 16) | (options & EVICT_ONLY ? 0 : 1U << 17);
    bool large = total > UINT16_MAX && (first || mode != STREAM_FIRST_LENGTH);
    memset(tx, 0, sizeof(*tx));
    memset(rx, 0, sizeof(*rx));
    tx->info = host | extended | ((large ? 5U : 3U) << 22) | bytes;
    tx->flow = options & DEFAULT_ROUTE ? DEFAULT_FLOW : RX_FLOW;
    tx->ret = TX_RING;
    tx->address = tx->original = (uintptr_t)hw.source;
    tx->length = tx->capacity = bytes;
    tx->control = command | destination | (AUTH_P1 << 25) | id | (final ? teardown : fragment);
    tx->context = (uint32_t)(uintptr_t)sc;
    tx->status = !final && mode == STREAM_NO_TRAILER ? 0 : DIGEST << 24;
    tx->ps[0] = options & DEFAULT_DEST ? 0xffff0000U : RX_RING << 16;
    tx->ps[1] = (EGRESS << 24) | ((large ? 16U : 8U) << 16) |
                (bytes > UINT16_MAX ? UINT16_MAX : bytes);
    if (large) {
        /* Extended authentication length option: total bits, high word first. */
        tx->ps[2] = (1U << 19) | (1U << 16);
        tx->ps[3] = (total * 8) >> 32;
        tx->ps[4] = (uint32_t)(total * 8);
    }
    rx->info = host;
    rx->address = rx->original = (uintptr_t)hw.destination;
    rx->length = rx->capacity = bytes;
}

static inline unsigned packetError(const Packet *rx) { return rx->flow >> 28; }
static inline unsigned psFlags(const Packet *rx) { return (rx->flow >> 24) & 15U; }
static inline unsigned flowId(const Packet *rx) { return rx->flow & 0x3fffU; }
static inline unsigned packetBytes(const Packet *rx) { return rx->info & SA3UL_PACKET_MAX; }
static inline unsigned psWords(const Packet *rx) { return (rx->info >> 22) & 63U; }

/* A correctly sized trailer can be inspected on a failed packet. Its
 * contents alone can never turn the completion into a successful hash. */
static inline bool readTrailer(const Packet *rx, uint8_t *digest)
{
    if (psWords(rx) != DIGEST / 4 || !(rx->info & (1U << 29)))
        return false;
    for (unsigned i = 0; i < DIGEST; ++i)
        digest[i] = rx->ps[i / 4] >> (24 - 8 * (i % 4));
    return true;
}

#ifdef SA3UL_BOOT
enum { COUNT = 8, CONTEXTS = 8, DMA_SPACE = 4096 };
#else
enum { COUNT = 8, CONTEXTS = 16, DMA_SPACE = 8192 };
#endif
typedef struct {
    uint64_t send[COUNT], receive[COUNT];
    Packet tx, rx;
    Context sc[CONTEXTS];
    uint64_t bulkReceive[COUNT];
} DmaRegion;
_Static_assert(sizeof(DmaRegion) <= DMA_SPACE && offsetof(DmaRegion, sc) % 128 == 0 &&
               sizeof(Context) == 384, "uncached aligned SA3UL storage");
extern DmaRegion dma;

enum { MCU_CONTEXTS = 8, SHORT_RX = CAPACITY - MCU_CONTEXTS * sizeof(Context) };

typedef struct {
    Packet tx, rx;
    Context initial, returned;
    Layout layout;
    StreamMode mode;
    unsigned options, ringIndex;
    bool mcu, submitted, completed, first, final, single, reusable;
} PacketTrace;
extern PacketTrace trace;

bool startComparison(Layout layout, Context *mcu);
bool startDiagnostic(Layout layout, unsigned options, unsigned id);
unsigned availableContexts(void);
void syncContext(Context *sc, bool before);
void readCacheStatus(void);
bool dmaOpen(void);
void dmaSubmit(unsigned index, uint32_t bytes);
bool dmaCollect(unsigned index, uint32_t bytes);
bool dmaIdle(void);
