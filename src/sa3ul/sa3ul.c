/* SHA packet lifetime, shared by the board and the host DMA model. */
#include "packet.h"

Accelerator hw = {.stage = "not probed"};
PacketTrace trace;
static uint64_t length, remaining;
static unsigned indexInRing, contextId, retired;
/* The Linux basic hash context is independent of message length. Keep
 * its ID and address private across calls, including intervening tests. */
static unsigned linuxMask;
static Context *active;
static bool pending;
static Context *placement;
static uint32_t bufferBytes;

bool bindBuffers(uint8_t *source, uint8_t *destination)
{
    return bindBuffersSized(source, destination, CAPACITY);
}

bool bindBuffersSized(uint8_t *source, uint8_t *destination, uint32_t bytes)
{
    if (pending || hw.quarantined || !source || !destination ||
        !bytes || bytes > SA3UL_PACKET_MAX ||
        (((uintptr_t)source | (uintptr_t)destination) & 127U))
        return false;
    hw.source = source;
    hw.destination = destination;
    bufferBytes = bytes;
    return true;
}

/* The next Ethernet session reopens the DMA rings. Keep rejected IDs
 * retired and preserve the immutable Linux context across sessions. */
void closeAccelerator(void)
{
    if (pending || remaining)
        hw.quarantined = true;
    stopAccelerator();
}

void abandonStream(void)
{
    /* A synchronous SD read may fail after an earlier fragment. Only
     * discard a stream after the current DMA has been collected. */
    if (remaining && !pending) {
        retired |= 1U << (contextId - 0x80U);
        remaining = 0;
    }
}

/* Never recycle a rejected ID, even in a different memory bank. */
unsigned availableContexts(void)
{
    return ((1U << CONTEXTS) - 1U) & ~(retired | linuxMask);
}

static bool quarantine(const char *reason)
{
    hw.stage = reason;
    hw.retry = false;
    hw.quarantined = true;
    stopAccelerator();
    return false;
}

bool probe(void)
{
    if (hw.quarantined || pending)
        return false;
    if (!hw.ready) {
        if (!dmaOpen())
            return false;
        indexInRing = 0;
    }
    if (hw.retry) {
        /* The rings are still configured. Preserve their hardware cursor and
         * never reuse a context the engine might have retained on error. */
        if (!dmaIdle())
            return quarantine("rings still occupied after rejection");
        hw.retry = false;
        hw.stage = "DMA idle; ready for fresh context";
    }
    return true;
}

bool continueHash(uint32_t bytes)
{
    if (hw.mcuReserved && bytes > SHORT_RX) {
        hw.stage = "reset to restore full RX buffer";
        return false;
    }
    if (!hw.ready || hw.retry || pending || !bytes || bytes > bufferBytes || bytes > remaining ||
        (bytes < remaining && bytes % 64) || (bytes >= 240 && bytes < 256)) {
        hw.stage = "invalid packet length or state";
        return false;
    }
    bool first = length == remaining;
    remaining -= bytes;
    preparePacket(&dma.tx, &dma.rx, active, contextId, length, bytes, !remaining, trace.options,
                  trace.mode, first);
    trace.ringIndex = indexInRing;
    trace.tx = dma.tx;
    trace.submitted = true;
    trace.completed = false;
    trace.first = first;
    trace.final = !remaining;
    trace.single = bytes == length;
    pending = true;
    dmaSubmit(indexInRing, bytes);
    ++hw.packets;
    return true;
}

static bool begin(uint64_t total, uint32_t bytes, Layout layout, bool mcu,
                  unsigned options, unsigned candidates, bool reusable, StreamMode mode)
{
    if (!hw.ready || hw.retry || pending || remaining || !total || total > UINT64_MAX / 8 ||
        !hw.source || !hw.destination)
        return false;
    trace.submitted = trace.completed = false;
    bool reuse = reusable && linuxMask;
    candidates = reuse ? linuxMask : candidates & availableContexts();
    if (mcu)
        candidates &= ((1U << MCU_CONTEXTS) - 1U) << (CONTEXTS - MCU_CONTEXTS);
    if (!candidates) {
        hw.stage = "no fresh contexts for this trial";
        return false;
    }
    if (mcu)
        hw.mcuReserved = true;
    if (hw.mcuReserved && bytes > SHORT_RX) {
        hw.stage = "reset to restore full RX buffer";
        return false;
    }
    length = remaining = total;
    /* IDs retired on error are never eligible, including across layouts. */
    unsigned slot = __builtin_ctz(candidates);
    contextId = 0x80U + slot;
    active = mcu ? &placement[slot - (CONTEXTS - MCU_CONTEXTS)] : &dma.sc[slot];
    /* am64_match_data for ti,am62-sa3ul uses nonsecure PRIV=0, PRIVID=0.
     * Only the diagnostic control cases use the old inferred attributes. */
    uint32_t attributes = options & LINUX_ATTRIBUTES ? 0 : hw.attributes;
    if (!reuse)
        configureContext(active, total, attributes, contextId, layout);
    trace.layout = layout;
    trace.mode = mode;
    trace.options = options;
    trace.mcu = mcu;
    trace.reusable = reusable;
    trace.initial = *active;
    if (mcu)
        syncContext(active, true);
    if (continueHash(bytes)) {
        if (reusable)
            linuxMask = 1U << slot;
        if (reuse)
            ++hw.reuses;
        return true;
    }
    remaining = 0;
    return false;
}

bool startHash(uint64_t total, uint32_t bytes)
{
    /* Linux supplies a 16-bit command length. Keep explicit flow 35 for
     * both short and long packets. MCU+ carries the full stream bit count. */
    if (total == bytes && total <= UINT16_MAX)
        return begin(total, bytes, LINUX_SHA, false, LINUX_SINGLE, availableContexts(), true, STREAM_TI);
    return begin(total, bytes, MCU_PLUS, false, LINUX_ATTRIBUTES, availableContexts(), false, STREAM_TI);
}

const char *streamName(StreamMode mode)
{
    static const char *const names[] = {
        "TI", "fragment-only", "context-length", "final-trailer", "first-length"
    };
    return (unsigned)mode < STREAM_COUNT ? names[mode] : "off";
}

bool startStream(uint64_t total, uint32_t bytes, StreamMode mode)
{
    if ((unsigned)mode >= STREAM_COUNT || bytes >= total || !bytes || bytes > bufferBytes ||
        bytes % 64 || (hw.mcuReserved && bytes > SHORT_RX))
        return false;
    return begin(total, bytes, MCU_PLUS, false, LINUX_ATTRIBUTES, availableContexts(), false, mode);
}

bool startComparison(Layout layout, Context *mcu)
{
    /* The Linux layout relies on a 16-bit single-packet command length.
     * Never select it for long messages or the streaming path. */
    placement = mcu;
    return begin(1024, 1024, layout, mcu != NULL, LINUX_ATTRIBUTES, availableContexts(), false, STREAM_TI);
}

bool startDiagnostic(Layout layout, unsigned options, unsigned id)
{
    if (id >= CONTEXTS || (options & DEFAULT_ROUTE && hw.defaultRxRc) ||
        (options & LINUX_ATTRIBUTES && hw.txCred.state == REG_OK))
        return false;
    return begin(1024, 1024, layout, false, options, 1U << id, false, STREAM_TI);
}

bool finishPacket(uint8_t digest[DIGEST])
{
    if (!pending || !hw.ready)
        return false;
    if (!dmaCollect(indexInRing, trace.tx.length))
        return quarantine(hw.stage);
    indexInRing = (indexInRing + 1) % COUNT;
    pending = false;
    trace.rx = dma.rx;
    if (trace.mcu)
        syncContext(active, false);
    trace.returned = *active;
    trace.completed = true;

    const Packet *rx = &trace.rx;
    /* dmaCollect already checked the physical ring. The J722S default
     * route echoes 0x3fff in the descriptor even on the bulk RX flow. */
    unsigned flow = flowId(rx);
    bool validFlow = trace.options & DEFAULT_ROUTE ?
                     (flow == DEFAULT_FLOW || flow == BULK_FLOW) : flow == RX_FLOW;
    if (rx->address != (uintptr_t)hw.destination || rx->original != (uintptr_t)hw.destination ||
        (rx->info >> 30) != 1 || packetBytes(rx) != trace.tx.length || !validFlow)
        return quarantine("unexpected RX buffer, type, length or flow");
    if (packetError(rx) || psFlags(rx)) {
        ++hw.rejected;
        remaining = 0;
        if (!dmaIdle())
            return quarantine("rings still occupied after rejection");
        retired |= 1U << (contextId - 0x80U);
        if (trace.reusable)
            linuxMask = 0;
        if (!availableContexts() && !linuxMask)
            return quarantine("no fresh contexts left");
        hw.retry = true;
        hw.stage = "packet rejected";
        return false;
    }
    if (trace.final && !readTrailer(rx, digest))
        return quarantine("invalid SHA-256 trailer");
    /* Never rewrite a retained context. A successful basic hash can use
     * the exact same immutable context again once the rings have drained.
     * Keep diagnostic evict-only contexts out of the allocator. */
    if (trace.reusable) {
        if (!dmaIdle())
            return quarantine("rings still occupied after hash");
        if (memcmp(&trace.initial, &trace.returned, sizeof(Context)))
            return quarantine("reusable SHA-256 context changed");
    } else if (trace.options & EVICT_ONLY) {
        retired |= 1U << (contextId - 0x80U);
    }
    hw.bytes += trace.tx.length;
    hw.digests += trace.final;
    hw.stage = remaining ? "fragment complete" : "digest received";
    return true;
}
