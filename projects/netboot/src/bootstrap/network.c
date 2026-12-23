/* One interface, IPv4 on the host's LAN. DHCP and ARP are bounded so a
 * disconnected cable or absent server still permits a verified offline boot. */
#include <string.h>
#include <mbedtls/sha256.h>
#include "ethernet.h"
#include "rx-copy.h"
#include "update.h"
#include "accelerator.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#else
#define RX_STAGE(stage) ((void)0)
#endif
#ifdef NETBOOT_RX_LAB
#include "lab.h"
#undef SERVER_PORT
#define SERVER_PORT LAB_PORT
#define PREFETCH_LINES prefetchLines
#else
#define PREFETCH_LINES 2U
#endif

enum { IP = 14, UDP = 34, DATA = 42, CLIENT = 49170, BLOCK = 1024 };
enum { MANIFEST = 0, DONE = SLOTS + 1, FAILED, BENCH_DONE };
enum { LARGE_BLOCK = 2, BENCHMARK = 4, MAX_BLOCK = 8, PLAIN_RX = 16, SD_SAMPLE = 32, CREDIT = 24 };
enum { STREAM = 64, LOOP = 128, GRANT = 256 };
_Static_assert(CREDIT + 1 < RX_COUNT, "allow for a borrowed frame and background traffic");
_Static_assert(CREDIT < 32, "single request mask");
static uint8_t tx[FRAME_SIZE] __attribute__((aligned(128)));
static const uint8_t *rx;
static uint8_t mac[6], server_mac[6];
static const uint8_t broadcast[6] = {255,255,255,255,255,255};
static uint32_t address, session;
static Manifest target;
static bool online;
static uint32_t payload, chunk;
static uint64_t file_size;

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)p[0] << 8 | p[1];
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) << 16 | get16(p + 2);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = v >> 8;
    p[1] = v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v);
}

static uint16_t checksum(const uint8_t *p, unsigned len, uint32_t sum)
{
    /* The RX pseudo-header is word aligned. Sum two network-order halfwords
     * per load; even a full frame cannot overflow the accumulator. */
    if (!((uintptr_t)p & 3U)) {
#ifdef NETBOOT_RTOS
        /* Sum native words in two independent 64-bit accumulators. Fold
         * carries and swap byte order once per datagram on little-endian R5. */
        uint64_t even = 0, odd = 0;
        while (len >= 32) {
            uint32_t words[8];
            memcpy(words, __builtin_assume_aligned(p, 4), 32);
            for (unsigned i = 0; i < 8; i += 2) {
                even += words[i];
                odd += words[i+1];
            }
            p += 32;
            len -= 32;
        }
        uint64_t wide = even + odd;
        uint32_t folded = (wide & 0xffffU) + ((wide >> 16) & 0xffffU) + (wide >> 32);
        while (folded >> 16) folded = (folded & 0xffffU) + (folded >> 16);
        sum += __builtin_bswap16(folded);
#endif
        while (len >= 4) {
            uint32_t word;
            __builtin_memcpy(&word, __builtin_assume_aligned(p, 4), 4);
            word = __builtin_bswap32(word);
            sum += (word >> 16) + (word & 0xffffU);
            p += 4;
            len -= 4;
        }
    }
    for (; len >= 2; p += 2, len -= 2)
        sum += get16(p);
    if (len)
        sum += (uint32_t)*p << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static void ethernet_header(const uint8_t dest[6], uint16_t protocol)
{
    memcpy(tx, dest, 6);
    memcpy(tx + 6, mac, 6);
    put16(tx + 12, protocol);
}

static void ipv4(const uint8_t dest[6], uint32_t ip, uint8_t protocol, unsigned bytes)
{
    ethernet_header(dest, 0x0800);
    uint8_t *h = tx + IP;
    memset(h, 0, 20);
    h[0] = 0x45;
    put16(h + 2, 20 + bytes);
    h[8] = 64;
    h[9] = protocol;
    put32(h + 12, address);
    put32(h + 16, ip);
    put16(h + 10, checksum(h, 20, 0));
}

static uint16_t udp_checksum(const uint8_t *frame, unsigned len)
{
    return checksum(frame + IP + 12, 8 + len, 17 + len);
}

static bool send_udp(unsigned bytes, bool dhcp, bool async)
{
    ipv4(dhcp ? broadcast : server_mac, dhcp ? UINT32_MAX : SERVER_IP, 17, bytes + 8);
    put16(tx + UDP, dhcp ? 68 : CLIENT);
    put16(tx + UDP + 2, dhcp ? 67 : SERVER_PORT);
    put16(tx + UDP + 4, bytes + 8);
    put16(tx + UDP + 6, 0);
    uint16_t sum = udp_checksum(tx, bytes + 8);
    put16(tx + UDP + 6, sum ? sum : 0xffff);
    return async ? ethernet_request(tx, bytes + DATA) : ethernet_send(tx, bytes + DATA);
}

static bool arp(uint32_t ip, const uint8_t *dest, bool reply)
{
    ethernet_header(dest, 0x0806);
    uint8_t *a = tx + IP;
    put32(a, 0x00010800);
    put16(a + 4, 0x0604);
    put16(a + 6, reply ? 2 : 1);
    memcpy(a + 8, mac, 6);
    put32(a + 14, address);
    if (reply)
        memcpy(a + 18, dest, 6);
    else
        memset(a + 18, 0, 6);
    put32(a + 24, ip);
    return ethernet_send(tx, DATA);
}

/* Consume auxiliary traffic while waiting for the requested UDP service. */
static unsigned parse_frame(bool dhcp, unsigned n, bool udpVerified)
{
    if (n < DATA || (memcmp(rx, mac, 6) && memcmp(rx, broadcast, 6)))
        return 0;
    const uint8_t *h = rx + IP;
    if (get16(rx + 12) == 0x0806 && address && get32(h) == 0x00010800 &&
        get16(h + 4) == 0x0604 && get32(h + 24) == address && !memcmp(h + 8, rx + 6, 6)) {
        if (get16(h + 6) == 1)
            arp(get32(h + 14), h + 8, true);
        if (get16(h + 6) == 2 && get32(h + 14) == SERVER_IP && !memcmp(h + 18, mac, 6))
            memcpy(server_mac, h + 8, 6);
        return 0;
    }
    unsigned len = get16(h + 2);
    if (get16(rx + 12) != 0x0800 || h[0] != 0x45 || len < 28 || len + IP > n ||
        (get16(h + 6) & 0x3fff) || checksum(h, 20, 0))
        return 0;
    len -= 20;
    if (!dhcp && get32(h + 16) != address)
        return 0;
    const uint8_t *u = rx + UDP;
    if (!dhcp && h[9] == 1 && get16(u) == 0x0800 && !checksum(u, len, 0)) {
        ipv4(rx + 6, get32(h + 12), 1, len);
        memcpy(tx + UDP, u, len);
        put32(tx + UDP, 0);
        put16(tx + UDP + 2, checksum(tx + UDP, len, 0));
        ethernet_send(tx, UDP + len);
        return 0;
    }
    if (h[9] != 17 || get16(u + 4) != len)
        return 0;
    if (get16(u + 6)) {
        RX_STAGE(RX_CHECKSUM);
#ifdef NETBOOT_RX_LAB
        bool check = labCheckUdp(udpVerified);
#else
        bool check = !udpVerified;
#endif
        if (check && udp_checksum(rx, len)) {
#ifdef NETBOOT_RX_LAB
            if (udpVerified) ++disagreements;
#endif
            return 0;
        }
        RX_STAGE(RX_PARSE);
    }
    if (get16(u) != (dhcp ? 67 : SERVER_PORT) || get16(u + 2) != (dhcp ? 68 : CLIENT) ||
        (!dhcp && get32(h + 12) != SERVER_IP))
        return 0;
    return len - 8;
}

static unsigned receive(bool dhcp)
{
    bool udpVerified;
    unsigned n = ethernet_receive(&rx, &udpVerified);
    return parse_frame(dhcp, n, udpVerified);
}

/* A Linux readback can outlast the host's ARP probes. Keep answering
 * while no data is in flight, without consuming a requested data frame. */
void network_service(void)
{
    if (online)
        receive(false);
}

static bool dhcp_request(uint32_t offered, uint32_t server)
{
    uint8_t *d = tx + DATA;
    memset(d, 0, 300);
    put32(d, 0x01010600); /* BOOTREQUEST, Ethernet, six-byte address */
    put32(d + 4, session);
    put16(d + 10, 0x8000);
    memcpy(d + 28, mac, 6);
    put32(d + 236, 0x63825363);
    d[240] = 53; d[241] = 1; d[242] = offered ? 3 : 1;
    d[243] = 61; d[244] = 7; d[245] = 1;
    memcpy(d + 246, mac, 6);
    d[252] = 55; d[253] = 1; d[254] = 1;
    if (offered) {
        put16(d + 255, 0x3204);
        put32(d + 257, offered);
        put16(d + 261, 0x3604);
        put32(d + 263, server);
    }
    d[offered ? 267 : 255] = 255;
    return send_udp(300, true, false);
}

static bool lease(void)
{
    uint32_t offered = 0, server = 0;
    for (unsigned phase = 0; phase < 2; ++phase) {
        bool ok = false;
        for (unsigned attempt = 0; attempt < 3 && !ok; ++attempt) {
            if (!dhcp_request(offered, server))
                return false;
            uint32_t start = milliseconds();
            while (milliseconds() - start < 1200) {
                unsigned n = receive(true);
                if (n < 244)
                    continue;
                const uint8_t *d = rx + DATA;
                if (d[0] != 2 || d[1] != 1 || d[2] != 6 || get32(d + 4) != session ||
                    memcmp(d + 28, mac, 6) || get32(d + 236) != 0x63825363)
                    continue;
                uint8_t type = 0;
                uint32_t from = 0, mask = 0;
                for (unsigned i = 240; i < n;) {
                    uint8_t tag = d[i++];
                    if (tag == 255 || i == n)
                        break;
                    if (!tag)
                        continue;
                    unsigned size = d[i++];
                    if (i + size > n) {
                        type = 0;
                        break;
                    }
                    if (tag == 53 && size == 1) type = d[i];
                    if (tag == 54 && size == 4) from = get32(d + i);
                    if (tag == 1 && size == 4) mask = get32(d + i);
                    i += size;
                }
                uint32_t ip = get32(d + 16);
                if (!ip || !from || type != (phase ? 5 : 2))
                    continue;
                if (phase && (ip != offered || from != server))
                    continue;
                if (phase && mask && ((ip ^ SERVER_IP) & mask)) {
                    report_log('E', "Server outside DHCP subnet");
                    return false;
                }
                server = from;
                offered = ip;
                ok = true;
                break;
            }
        }
        if (!ok)
            return false;
    }
    address = offered;
    return true;
}

static bool resolve(void)
{
    memset(server_mac, 0, 6);
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (!arp(SERVER_IP, broadcast, false))
            return false;
        uint32_t start = milliseconds();
        while (milliseconds() - start < 500) {
            receive(false);
            if (get32(server_mac) || get16(server_mac + 4))
                return true;
        }
    }
    return false;
}

/* HMAC protects requests, the manifest and chunk proofs. */
static mbedtls_sha256_context inner_key, outer_key;

static void prepare_keys(void)
{
    static const uint8_t key[32] = PAIRING_KEY;
    uint8_t pad[64];
    for (unsigned pass = 0; pass < 2; ++pass) {
        mbedtls_sha256_context *ctx = pass ? &outer_key : &inner_key;
        memset(pad, pass ? 0x5c : 0x36, sizeof(pad));
        for (unsigned i = 0; i < 32; ++i)
            pad[i] ^= key[i];
        mbedtls_sha256_starts_ret(ctx, 0);
        mbedtls_sha256_update_ret(ctx, pad, sizeof(pad));
    }
}

static void sign_packet(const uint8_t *data, unsigned length, uint8_t tag[32])
{
    uint32_t t = stamp();
    mbedtls_sha256_context ctx;
    mbedtls_sha256_clone(&ctx, &inner_key);
    mbedtls_sha256_update_ret(&ctx, data, length);
    mbedtls_sha256_finish_ret(&ctx, tag);
    mbedtls_sha256_clone(&ctx, &outer_key);
    mbedtls_sha256_update_ret(&ctx, tag, 32);
    mbedtls_sha256_finish_ret(&ctx, tag);
    charge(&perf.hmac, t);
}

void hash_benchmark(bool hmac)
{
    uint8_t *data = transfer_buffer(0), tag[32];
    memset(data, 0x5a, BLOCK);
    prepare_keys();
    uint64_t start = microseconds();
    for (unsigned i = 0; i < 1024; ++i) {
        if (hmac)
            sign_packet(data, BLOCK, tag);
        else
            mbedtls_sha256_ret(data, BLOCK, tag, 0);
        data[0] = tag[0];
    }
    uint64_t elapsed = microseconds() - start;
    report_begin("Hash benchmark (1024 x 1 KiB)");
    report_rate(hmac ? "HMAC-SHA256" : "SHA-256", 1024 * BLOCK, elapsed);
    report_end();
}

typedef struct __attribute__((packed)) {
    char magic[4];
    uint32_t session, op;
    uint8_t id[32];
    uint64_t offset;
    uint32_t mask;
} Header;
_Static_assert(sizeof(Header) == 56 && TRANSFER_CAPACITY == 128 * BLOCK &&
               RX_PAD + DATA + sizeof(Header) + 1344 + 64 <= FRAME_SIZE &&
               DATA - IP + sizeof(Header) + 1344 + 64 <= 1500 &&
               (RX_PAD + DATA + sizeof(Header)) % 8 == 0,
               "UDP range format");

static bool request(unsigned op, uint64_t offset, unsigned mask)
{
    Header h = {.magic = "BYQ4", .session = session, .op = op, .offset = offset, .mask = mask};
    if (op & GRANT) h.magic[3] = '5';
    if (op != MANIFEST)
        memcpy(h.id, manifest_id(&target), 32);
    memcpy(tx + DATA, &h, sizeof(h));
    sign_packet(tx + DATA, sizeof(h), tx + DATA + sizeof(h));
    bool data = ((op & ~GRANT) >= 1 && (op & ~GRANT) <= SLOTS) || (op & ~GRANT) == P4_OP;
    uint32_t t = stamp();
    bool sent = send_udp(sizeof(h) + 32, false, data);
    if (data) {
        charge(&perf.tx, t);
        ++perf.requests;
    }
    return sent;
}

static bool authenticated(const uint8_t *body, unsigned bytes)
{
    uint8_t tag[32], diff = 0;
    sign_packet(body, bytes, tag);
    for (unsigned i = 0; i < sizeof(tag); ++i)
        diff |= tag[i] ^ body[bytes + i];
    if (diff)
        ++perf.rejected;
    return !diff;
}

static unsigned reply(unsigned op, Header *h)
{
    uint32_t t = stamp();
    bool udpVerified;
    unsigned n = ethernet_receive(&rx, &udpVerified);
    RX_STAGE(RX_PARSE);
    if (!n) {
        if (perf.mhz) {
            charge(&perf.idle, t);
            ++perf.empty_polls;
        }
        return 0;
    }
    unsigned len = parse_frame(false, n, udpVerified);
    RX_STAGE(RX_PROTOCOL);
    charge(&perf.udp, t);
    if (len < sizeof(*h))
        return 0;
    const uint8_t *body = rx + DATA;
    memcpy(h, body, sizeof(*h));
    if (memcmp(h->magic, "BYR4", 4) || h->session != session || h->op != op ||
        (op && memcmp(h->id, manifest_id(&target), 32)))
        return 0;
    /* Payload is tentative until fetch() verifies the entire chunk. */
    if ((op >= 1 && op <= SLOTS) || op == P4_OP)
        return len - sizeof(*h);
    if (len < sizeof(*h) + 32 || !authenticated(body, len - 32))
        return 0;
    return len - 32 - sizeof(*h);
}

#ifdef NETBOOT_RTOS
bool largeBursts = true;
bool useStream = true;
enum { SAFE_BURST = 16 };
_Static_assert(PIPE_BYTES == 64 * BLOCK, "two selective masks per input");

/* Each window can have four independently timed v4 selective requests. */
static bool issueBurst(Window *w)
{
    unsigned first = w->issued, n = w->packets - first;
    if (n > stats.burst) n = stats.burst;
    uint32_t mask = UINT32_MAX >> (32 - n);
    w->sent[w->bursts] = microseconds();
    w->first[w->bursts] = first;
    w->waiting |= 1U << w->bursts++;
    if (!request(w->op, w->offset + first * payload, mask))
        return false;
    for (unsigned i = first; i < first + n; ++i)
        w->need[i / 32] |= 1U << (i % 32);
    w->issued += n;
    w->outstanding += n;
    w->last = milliseconds();
    return true;
}

static void arrival(Window *w, unsigned index)
{
    uint64_t now = microseconds();
    if (w->waiting) {
        unsigned i = w->bursts - 1;
        while (i && index < w->first[i]) --i;
        if (w->waiting & (1U << i)) {
            uint64_t latency = now - w->sent[i];
            stats.firstUs += latency;
            if (latency > stats.maxFirstUs) stats.maxFirstUs = latency;
            ++stats.responses;
            w->waiting &= ~(1U << i);
        }
    }
    if (stats.lastPacket) {
        uint64_t gap = now - stats.lastPacket;
        if (gap >= 100) ++stats.gaps;
        if (gap > stats.maxGapUs) stats.maxGapUs = gap;
    }
    stats.lastPacket = now;
}

/* The manager polls MMC1 only for local reads after the RX worker drains. */
void network_poll(const uint8_t *dest) { (void)dest; }
#else
/* One window is being received, the other belongs to the hash/SD path.
 * Coordinate up to four selective masks, but never burst 128 packets into
 * a small DMA ring. Refill credits before the last request has drained. */
typedef struct {
    uint8_t *dest;
    uint64_t offset;
    uint32_t op, bytes, packets, issued, outstanding, need[4], last;
    mbedtls_sha256_context hash;
    uint32_t hashed;
    uint8_t digest[32];
    bool failed, hardware;
} Window;
static Window window;

static void issue(void)
{
    uint32_t left = window.packets - window.issued;
    if (!left || window.outstanding > CREDIT / 2)
        return;
    unsigned n = CREDIT - window.outstanding;
    if (n > left)
        n = left;
    uint32_t first = window.issued;
    if (!request(window.op, window.offset + first * payload, (1U << n) - 1U)) {
        window.failed = true;
        return;
    }
    for (unsigned i = first; i < first + n; ++i)
        window.need[i / 32] |= 1U << (i % 32);
    window.issued += n;
    window.outstanding += n;
}

static void begin_window(unsigned slot, uint64_t offset, uint8_t *dest, uint32_t bytes)
{
    memset(&window, 0, sizeof(window));
    window.dest = dest;
    window.op = slot_op(slot);
    window.offset = offset;
    window.bytes = bytes;
    window.packets = (bytes + payload - 1) / payload;
    window.hardware = accelerate_window(bytes);
    if (!window.hardware)
        mbedtls_sha256_starts_ret(&window.hash, 0);
    issue();
    window.last = milliseconds();
}
#endif

static void poll_packet(Window *w, Window **active, unsigned count)
{
    Header h;
    unsigned n = reply(w->op, &h);
    if (!n)
        return;
    if (active && h.offset >= w->offset) {
        uint64_t distance = h.offset - w->offset;
        if (distance >= count * chunk) return;
        w = active[(uint32_t)distance / chunk];
    }
    if (h.offset < w->offset || h.offset - w->offset >= w->bytes)
        return;
    uint32_t pos = (uint32_t)(h.offset - w->offset), index = pos / payload;
    if (pos % payload)
        return;
    uint32_t bit = 1U << (index % 32);
    if (index >= w->issued || !(w->need[index / 32] & bit)) {
        ++perf.duplicates;
        return;
    }
    const uint8_t *data = rx + DATA + sizeof(h);
    unsigned size = w->bytes - pos > payload ? payload : w->bytes - pos;
    /* Packet zero must carry SHA256(chunk) and HMAC(header || digest).
     * Its bit stays missing until the proof is authenticated. The other
     * packets cannot replace any accepted bytes, even after hashing. */
    if (!index) {
        RX_STAGE(RX_PROOF);
        if (h.mask != w->bytes || n != size + 64 || !authenticated(rx + DATA, sizeof(h) + 32))
            return;
        memcpy(w->digest, data, 32);
        data += 64;
    } else if (h.mask || n != size) {
        return;
    }
    RX_STAGE(RX_COPY);
    uint32_t t = stamp();
    copy_payload(w->dest + pos, data, size, PREFETCH_LINES);
    charge(&perf.copy, t);
    RX_STAGE(RX_CONTROL);
    ++perf.packets;
    w->need[index / 32] &= ~bit;
    --w->outstanding;
#ifdef NETBOOT_RTOS
    arrival(w, index);
#else
    w->last = milliseconds();
    issue();
#endif
}

#ifdef NETBOOT_RTOS
/* A signed v5 grant covers only reserved, consecutive windows. The host
 * still returns the v4 authenticated proof at each window boundary. Lost
 * packets are repaired with the original selective request format. */
static bool grant(Window **active, unsigned count)
{
    unsigned first = 0;
    while (first < count && active[first]->issued) ++first;
    if (first == count || (first && count - first < stats.depth / 2)) return true;
    uint64_t start = microseconds();
    if (!request(active[first]->op | GRANT, active[first]->offset, count - first)) return false;
    for (unsigned i = first; i < count; ++i) {
        Window *item = active[i];
        unsigned n = (item->bytes + payload - 1) / payload;
        item->packets = item->issued = item->outstanding = n;
        item->need[0] = n >= 32 ? UINT32_MAX : (1U << n) - 1;
        item->need[1] = n > 32 ? UINT32_MAX >> (64 - n) : 0;
        item->bursts = 1;
        item->waiting = i == first;
        item->sent[0] = start;
        if (i) ++stats.prefetched;
    }
    return true;
}

bool receive_windows(Window **active, unsigned count)
{
    Window *w = active[0];
    unsigned retry = 0;
    uint32_t retry_start = 0;
    if (stats.streaming && stats.burst == 32) {
        if (!grant(active, count)) return false;
    } else for (unsigned i = 0; i < count; ++i) {
        Window *item = active[i];
        if (item->issued) continue;
        item->packets = (item->bytes + payload - 1) / payload;
        while (item->issued < item->packets)
            if (!issueBurst(item)) return false;
        if (i) ++stats.prefetched;
    }
    /* A queued window may have waited for a previous retransmission. */
    w->last = milliseconds();
    while (w->outstanding) {
        uint32_t accepted = perf.packets;
        poll_packet(w, active, count);
        RX_STAGE(RX_CONTROL);
        /* Reordering within the credit range is progress. Only previously
         * missing, validated packets can extend the inactivity deadline. */
        if (accepted != perf.packets) {
            w->last = milliseconds();
            continue;
        }
        if (!w->outstanding || milliseconds() - w->last < (40U << retry))
            continue;
        if (retry == 4) return false;
        if (!retry) retry_start = w->last;
        ++retry;
        ++perf.retries;
        stats.burst = SAFE_BURST;
        if (stats.depth > 1) {
            stats.depth = (stats.depth + 1) / 2;
            ++stats.backoffs;
        }
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t mask = w->need[i];
            if (!mask) continue;
            perf.missing += __builtin_popcount(mask);
            if (!request(w->op, w->offset + i * 32 * payload, mask))
                return false;
        }
        w->last = milliseconds();
    }
    if (retry) perf.retry += (milliseconds() - retry_start) * 1000U;
    else if ((stats.received & 63) == 63 && stats.depth < stats.maxDepth) {
        ++stats.depth;
        if (largeBursts) stats.burst = 32;
    }
    return true;
}
#else
/* Only the contiguous prefix is safe to hash, even with several ranges
 * outstanding, reversed delivery, or selective retransmissions. */
static uint32_t contiguous(void)
{
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t missing = window.need[i];
        if (missing)
            return (i * 32U + __builtin_ctz(missing)) * payload;
    }
    return window.issued == window.packets ? window.bytes : 0;
}

static uint32_t hash_prefix(uint32_t limit)
{
    uint32_t ready = contiguous();
    if (ready <= window.hashed)
        return 0;
    uint32_t count = ready - window.hashed;
    if (count > limit)
        count = limit;
    uint32_t t = stamp();
    mbedtls_sha256_update_ret(&window.hash, window.dest + window.hashed, count);
    charge(&perf.hash, t);
    window.hashed += count;
    return count;
}

void network_poll(const uint8_t *dest)
{
    if (window.dest != dest || window.failed)
        return;
    if (window.outstanding) {
        uint32_t packets = perf.packets;
        poll_packet(&window, NULL, 0);
        perf.overlap_packets += perf.packets - packets;
    }
    if (!window.hardware)
        perf.overlap_hash += hash_prefix(BLOCK);
}

static bool fill_window(void)
{
    unsigned retry = 0;
    uint32_t retry_start = 0;
    while (window.outstanding && !window.failed) {
        poll_packet(&window, NULL, 0);
        uint32_t t = stamp();
        uint64_t hashed = perf.hash;
        if (!window.hardware)
            hash_prefix(payload);
        bool expired = window.outstanding && milliseconds() - window.last >= (40U << retry);
        if (perf.mhz)
            perf.loop += (uint32_t)(cycle_count() - t) - (perf.hash - hashed);
        if (!expired)
            continue;
        if (retry == 4) {
            perf.retry += (milliseconds() - retry_start) * 1000U;
            return false;
        }
        if (!retry)
            retry_start = window.last;
        ++retry;
        ++perf.retries;
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t mask = window.need[i];
            if (!mask)
                continue;
            perf.missing += __builtin_popcount(mask);
            if (!request(window.op, window.offset + i * 32 * payload, mask))
                return false;
        }
        window.last = milliseconds();
    }
    if (retry)
        perf.retry += (milliseconds() - retry_start) * 1000U;
    return !window.failed && window.issued == window.packets;
}

static bool fetch(unsigned slot, uint64_t offset, uint8_t *dest, uint32_t bytes)
{
    if (!window.dest)
        begin_window(slot, offset, dest, bytes);
    if (window.dest != dest || window.offset != offset || window.bytes != bytes || window.op != slot_op(slot))
        return false;
    for (unsigned attempt = 0; ; ++attempt) {
        if (!fill_window())
            return false;
        uint8_t digest[32];
        if (window.hardware) {
            /* Never run this from netboot_sd_poll: the other buffer is
             * still owned by MMC1 until the preceding write returns. */
            if (contiguous() != bytes)
                return false;
            uint32_t t = stamp();
            bool ok = window_digest(dest, bytes, digest);
            charge(&perf.hash, t);
            if (!ok)
                return false;
        } else {
            hash_prefix(bytes);
            uint32_t t = stamp();
            int rc = mbedtls_sha256_finish_ret(&window.hash, digest);
            charge(&perf.hash, t);
            if (rc || window.hashed != bytes)
                return false;
        }
        if (!memcmp(digest, window.digest, sizeof(digest))) {
            ++perf.chunks;
            break;
        }
        /* A missing datagram has a selective retry. A digest mismatch
         * identifies only the chunk, so retry it once with a fresh proof. */
        ++perf.bad_chunks;
        if (attempt)
            return false;
        ++perf.retries;
        perf.missing += window.packets;
        begin_window(slot, offset, dest, bytes);
    }
    window.dest = NULL;
    uint64_t next = offset + bytes;
    if (next < file_size) {
        uint64_t count = file_size - next;
        uint8_t *other = transfer_buffer(dest == transfer_buffer(0) ? 1 : 0);
        begin_window(slot, next, other, count < chunk ? (uint32_t)count : chunk);
    }
    return true;
}
#endif

#ifdef NETBOOT_RTOS
static unsigned scratch;
#endif
static bool receive_sample(void)
{
    unsigned slot = 0;
    for (unsigned i = 1; i < slot_count(&target); ++i)
        if (artifact(&target,i)->size > artifact(&target,slot)->size)
            slot = i;
    file_size = artifact(&target,slot)->size;
    uint32_t limit = (8U << 20) / payload * payload;
#ifdef NETBOOT_RTOS
    if (scratch != 1) limit = (sampleMiB << 20) / payload * payload;
#endif
    if (file_size > limit)
        file_size = limit;
    uint64_t start = microseconds();
#ifdef NETBOOT_RTOS
    if (scratch) {
        perf.scratch = scratch;
        return scratch_benchmark(slot, file_size, chunk);
    }
    if (!pipeline_run(slot, file_size, chunk, 0, NULL))
        return false;
#else
    unsigned index = 0;
    for (uint32_t pos = 0; pos < file_size; pos += chunk) {
        uint32_t size = (uint32_t)file_size - pos;
        if (!fetch(slot, pos, transfer_buffer(index), size < chunk ? size : chunk))
            return false;
        index ^= 1;
    }
#endif
    perf.rx_usec = microseconds() - start;
    perf.rx_bytes = file_size;
    return true;
}

#ifndef NETBOOT_RTOS
static bool fetch_artifact(unsigned slot, uint64_t offset, uint8_t *dest, uint32_t bytes)
{
    file_size = artifact(&target,slot)->size;
    return fetch(slot, offset, dest, bytes);
}
#endif

static bool negotiate(bool benchmark, bool profile, bool *force)
{
#ifdef NETBOOT_RTOS
    const uint32_t capacity = PIPE_BYTES / BLOCK;
#else
    const uint32_t capacity = TRANSFER_CAPACITY / BLOCK;
#endif
    uint32_t mode = benchmark ? BENCHMARK | (profile ? 0 : PLAIN_RX) : 0;
#ifdef NETBOOT_RTOS
    if (scratch) mode |= SD_SAMPLE;
    if (scratch == 2) mode |= LOOP;
    if (benchmark && scratch != 1 && sampleMiB != 8) mode |= sampleMiB << 16;
    if (useStream && largeBursts) mode |= STREAM;
#endif
    uint32_t offer = (capacity << 8) | mode;
    memset(&target, 0, sizeof(target));
    for (unsigned retry = 0; retry < 4; ++retry) {
#ifdef NETBOOT_RTOS
        /* Unextended v4 servers only recognize the original 8 MiB sample. */
        if (retry == 2 && (mode & STREAM)) {
            mode &= ~STREAM;
            offer = (capacity << 8) | mode;
        }
#endif
        /* Advertise capacity for card-sized FAT volumes. Legacy servers
         * only accept a zero offset; retry those after the first offers. */
        uint32_t capacity_offer = retry < 2 && !benchmark ? card_capacity() : 0;
        if (!request(MANIFEST, capacity_offer, offer)) {
            report_log('E', "Manifest request failed");
            return false;
        }
        uint32_t start = milliseconds();
        while (milliseconds() - start < 500) {
            Header h;
            unsigned bytes = reply(MANIFEST, &h);
            if ((bytes != LEGACY_SIZE && bytes != sizeof(target)) || h.offset)
                continue;
            memcpy(&target, rx + DATA + sizeof(h), bytes);
            if (bytes != manifest_size(&target) || memcmp(h.id, manifest_id(&target), 32)) {
                report_log('E', "Manifest ID mismatch");
                return false;
            }
            unsigned packets = (h.mask >> 8) & 255U;
            payload = h.mask & MAX_BLOCK ? 1344U : h.mask & LARGE_BLOCK ? 1280U : BLOCK;
            unsigned cap = mode & STREAM ? h.mask >> 27 : 0;
            if (((h.mask & ~(0xff01U | LARGE_BLOCK | MAX_BLOCK)) ^ (cap << 27)) != mode ||
                (h.mask & (MAX_BLOCK | LARGE_BLOCK)) == (MAX_BLOCK | LARGE_BLOCK) ||
                packets < 8 || packets > 128 || (packets & (packets - 1)) ||
                packets * payload > capacity * BLOCK) {
                report_log('E', "Invalid transfer configuration");
                return false;
            }
            chunk = packets * payload;
#ifdef NETBOOT_RTOS
            stats.burst = largeBursts ? 32 : SAFE_BURST;
            stats.streaming = mode & STREAM;
            stats.depth = inflight;
            if (cap && stats.depth > cap) stats.depth = cap;
            if (stats.depth * packets > RX_COUNT * 3 / 4)
                stats.depth = RX_COUNT * 3 / 4 / packets;
            stats.maxDepth = stats.depth;
            report_geometry(packets, payload, stats.depth);
#else
            report_geometry(packets, payload, CREDIT);
            memset(&window, 0, sizeof(window));
#endif
            *force = h.mask & 1;
            return true;
        }
    }
    report_log('E', "Manifest timeout");
    return false;
}

static bool download(bool benchmark, bool profile, bool force)
{
    TransferProgress progress = {.chunk = chunk};
    memset(&perf, 0, sizeof(perf));
    if (profile)
        perf.mhz = profile_clock_mhz();
    uint64_t begin = microseconds();
    online = true;
    bool ok;
    if (!manifest_valid(&target)) {
        report_log('E', "Invalid manifest or image too large for this card");
        ok = false;
    } else {
#ifdef NETBOOT_RX_LAB
        ok = benchmark && !scratch && receive_sample();
#else
        ok = benchmark ? receive_sample() :
#ifdef NETBOOT_RTOS
              install(&target, NULL, force, &progress);
#else
              install(&target, fetch_artifact, force, &progress);
#endif
#endif
    }
    online = false;
    perf.elapsed = microseconds() - begin;
    save_metrics();
#ifndef NETBOOT_RTOS
    memset(&window, 0, sizeof(window));
#endif
    request(ok ? (benchmark ? BENCH_DONE : DONE) : FAILED, 0, 0);
    if (ok && progress.bytes)
        progress_summary(&progress);
    if (benchmark || progress.bytes || !ok)
        report_metrics();
    return ok;
}

static bool start_ethernet(void)
{
    if (!ethernet_open(mac)) return false;
    session = milliseconds() ^ get32(mac + 2);
    if (!lease()) {
        report_log('E', "DHCP failed");
        return false;
    }
    report_log('I', "DHCP: %u.%u.%u.%u", address >> 24, address >> 16 & 255,
               address >> 8 & 255, address & 255);
    report_log('I', "Server: %u.%u.%u.%u:%u", SERVER_IP >> 24, SERVER_IP >> 16 & 255,
               SERVER_IP >> 8 & 255, SERVER_IP & 255, SERVER_PORT);
    if (!resolve()) {
        report_log('E', "ARP timeout");
        return false;
    }
    return true;
}

static bool run_network(bool benchmark, bool profile)
{
    bool result = false;
#ifdef NETBOOT_RTOS
    /* An unsuccessful link or negotiation must not report a prior run. */
    stats = (PipelineStats){0};
    memset(&perf, 0, sizeof(perf));
    save_metrics();
#endif
    prepare_keys();
    address = 0;
    report_begin("Starting Ethernet");
    bool connected = start_ethernet();
    report_end();
    if (connected) {
        report_begin("Transfer configuration");
        bool ready = accelerator_open();
#ifdef NETBOOT_RTOS
        if (ready) pipeline_open();
#endif
        bool force = false;
        bool configured = ready && negotiate(benchmark, profile, &force);
        report_end();
        if (configured) result = download(benchmark, profile, force);
#ifdef NETBOOT_RTOS
        if (ready) pipeline_close();
#endif
        /* Ethernet owns the shared PKTDMA clock; release SA first. */
        accelerator_close();
    }
    ethernet_close();
    return result;
}

bool network_update(void) { return run_network(false, true); }
bool network_benchmark(void) { return run_network(true, true); }
bool network_benchmark_plain(void) { return run_network(true, false); }
#ifdef NETBOOT_RTOS
bool network_sd_benchmark(void)
{
    scratch = 1;
    bool ok = run_network(true, true);
    scratch = 0;
    return ok;
}

bool network_sd_loop(void)
{
    scratch = 2;
    bool ok = run_network(true, true);
    scratch = 0;
    return ok;
}
#endif
