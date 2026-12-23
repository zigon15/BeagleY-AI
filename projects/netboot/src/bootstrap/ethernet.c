/* BeagleY-AI: CPSW3G port 1, DP83867 at MDIO address 0, RGMII-RXID.
 * Use SCI direct (no DM thread), one mapped PKTDMA channel per direction,
 * and dual rings. Only the WKUP R5F is running. */
#include <stddef.h>
#include <string.h>
#include <drivers/pinmux.h>
#include <drivers/soc.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/CycleCounterP.h>
#include <kernel/dpl/DebugP.h>
#include "ethernet.h"
#include "progress.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#endif

#define REG(base, off) (*(volatile uint32_t *)((uintptr_t)(base) + (off)))
#define CPSW (CSL_CPSW0_NUSS_BASE + 0x20000U)
#define MDIO (CSL_CPSW0_NUSS_BASE + 0xf00U)
#define ALE (CPSW + 0x1e000U)
#define HOST (CPSW + 0x1000U)
#define PORT1 (CPSW + 0x2000U)
#define MAC (PORT1 + 0x330U)
#define ENABLE (1U << 31)
#define DMA TISCI_DEV_DMASS0_PKTDMA_0
#define CHANNEL 19U
#define TX_RING 19U
#define RX_FLOW 19U
#define RX_RING (99U + RX_FLOW)
#define TX_RT (CSL_DMASS0_PKTDMA_TCHANRT_BASE + CHANNEL * 0x1000U)
#define RX_RT (CSL_DMASS0_PKTDMA_RCHANRT_BASE + CHANNEL * 0x1000U)
#define PEER 0x220U
#define TIMEOUT 1000000U
#ifdef NETBOOT_RTOS
#define RING_SIZE 1024U
#else
#define RING_SIZE 32U
#endif

/* CPPI5 host descriptor, extended packet info and four PS words. */
typedef struct {
    uint32_t info[4];
    uint64_t next, buffer;
    uint32_t length, original_length;
    uint64_t original;
    uint32_t epib[4], ps[4], pad[12];
} Packet;
_Static_assert(sizeof(Packet) == 128, "CPPI5 host descriptor");

/* Descriptors are uncached; frames use explicit cache maintenance. */
static struct {
    uint64_t tx[RING_SIZE], rx[RING_SIZE];
    Packet send, receive[RX_COUNT];
} dma __attribute__((section(".netdma"), aligned(128)));
static uint8_t frames[RX_COUNT][FRAME_SIZE] __attribute__((section(".netrx"), aligned(128)));
#ifdef NETBOOT_RTOS
_Static_assert(RX_COUNT < RING_SIZE && sizeof(dma) <= 0x40000 && sizeof(frames) <= 0xc0000 &&
               FRAME_SIZE % 128 == 0, "DDR Ethernet pool overflow");
#else
_Static_assert(RX_COUNT < RING_SIZE && sizeof(dma) <= 4096 && sizeof(frames) <= 0xa000 &&
               FRAME_SIZE % 128 == 0, "PKTDMA SRAM overflow or shared cache lines");
#endif
static Packet *borrowed;
static uint8_t request_frame[256] __attribute__((aligned(128)));
static bool tx_pending;

typedef struct {
    uint64_t *entries;
    uint32_t id, head, tail;
} Ring;
static Ring tx, rx;
static bool powered, dma_powered, tx_paired, rx_paired, tx_failed;

uint64_t microseconds(void)
{
    return ClockP_getTimeUsec();
}

uint32_t milliseconds(void)
{
    /* NoRTOS ClockP is configured for one tick per millisecond. */
    return ClockP_getTicks();
}

uint32_t profile_clock_mhz(void)
{
    uint64_t hz = SOC_getSelfCpuClk();
    CycleCounterP_init(hz);
    return (uint32_t)((hz + 500000) / 1000000);
}

uint32_t cycle_count(void)
{
    return CycleCounterP_getCount32();
}

static const Pinmux_PerCfg_t pins[] = {
#define IN(pin) {PIN_##pin, PIN_MODE(0) | PIN_INPUT_ENABLE | PIN_PULL_DISABLE}
#define OUT(pin) {PIN_##pin, PIN_MODE(0) | PIN_PULL_DISABLE}
    IN(MDIO0_MDIO), OUT(MDIO0_MDC),
    IN(RGMII1_RXC), IN(RGMII1_RX_CTL), IN(RGMII1_RD0), IN(RGMII1_RD1),
    IN(RGMII1_RD2), IN(RGMII1_RD3), OUT(RGMII1_TXC), OUT(RGMII1_TX_CTL),
    OUT(RGMII1_TD0), OUT(RGMII1_TD1), OUT(RGMII1_TD2), OUT(RGMII1_TD3),
    {PINMUX_END, 0}
#undef IN
#undef OUT
};

/* Manual MDIO avoids the K3 MDIO state-machine erratum. MANUALIF bits:
 * 2 MDC, 1 output-enable, 0 data. Sample before the rising edge. */
static unsigned bit(uint32_t output)
{
    REG(MDIO, 0x30) = output;
    for (volatile unsigned i = 0; i < 40; i++) {}
    unsigned data = REG(MDIO, 0x30) & 1;
    REG(MDIO, 0x30) = output | 4;
    for (volatile unsigned i = 0; i < 40; i++) {}
    return data;
}

static void shift(uint32_t value, unsigned bits)
{
    while (bits)
        bit(2U | ((value >> --bits) & 1U));
}

static uint16_t phy_read(unsigned reg)
{
    shift(UINT32_MAX, 32);
    shift((6U << 10) | reg, 14);
    bit(0);
    unsigned nack = bit(0);
    uint16_t value = 0;
    for (unsigned i = 0; i < 16; ++i)
        value = (value << 1) | bit(0);
    bit(0);
    return nack ? 0xffff : value;
}

static void phy_write(unsigned reg, uint16_t value)
{
    shift(UINT32_MAX, 32);
    shift((5U << 10) | reg, 14);
    shift(2, 2);
    shift(value, 16);
    bit(0);
}

static void phy_extended(unsigned reg, unsigned mask, unsigned value)
{
    phy_write(13, 0x1f);
    phy_write(14, reg);
    phy_write(13, 0x401f);
    phy_write(14, (phy_read(14) & ~mask) | value);
}

static bool link_up(uint32_t *control)
{
    REG(MDIO, 4) = 0;
    REG(MDIO, 0x34) |= ENABLE;
    uint32_t id = (uint32_t)phy_read(2) << 16 | phy_read(3);
    report_log('I', "MDIO: PHY 0, ID 0x%08x", id);
    if ((id & 0xfffffff0U) != 0x2000a230U) {
        report_log('E', "Unrecognized Ethernet PHY");
        return false;
    }
    phy_write(0x10, (phy_read(0x10) & ~0xcc00U) | 0x4000U);
    phy_extended(0x86, 15, 7);     /* RX delay 2 ns */
    phy_extended(0x32, 3, 1);      /* PHY RX delay only, SoC delays TX */
    phy_extended(0x170, 31, 31);   /* minimum output impedance */
    phy_write(0, 0x1200);          /* enable and restart auto-negotiation */
    uint32_t start = milliseconds();
    while (milliseconds() - start < 5000) {
        uint16_t status = phy_read(0x11);
        if (status != 0xffff && (status & (1U << 10)) && (phy_read(1) & 0x20)) {
            unsigned speed = status >> 14;
            *control = (1U << 5) | ((status >> 13) & 1U);
            *control |= speed == 2 ? 1U << 7 : speed == 1 ? 1U << 15 : 1U << 18;
            report_log('I', "Link: %u Mbps", speed == 2 ? 1000 : speed == 1 ? 100 : 10);
            return true;
        }
        ClockP_usleep(20000);
    }
    report_log('E', "Link timeout");
    return false;
}

static bool ring_open(Ring *r, uint32_t id, uint64_t *entries)
{
    *r = (Ring){.entries = entries, .id = id};
    struct tisci_msg_rm_ring_cfg_req req = {
        .nav_id = DMA, .index = id, .addr_lo = (uintptr_t)entries,
        .count = RING_SIZE, .mode = TISCI_MSG_VALUE_RM_RING_MODE_RING,
        .size = TISCI_MSG_VALUE_RM_RING_SIZE_8B,
        .valid_params = TISCI_MSG_VALUE_RM_RING_ADDR_LO_VALID | TISCI_MSG_VALUE_RM_RING_ADDR_HI_VALID |
                        TISCI_MSG_VALUE_RM_RING_COUNT_VALID | TISCI_MSG_VALUE_RM_RING_MODE_VALID |
                        TISCI_MSG_VALUE_RM_RING_SIZE_VALID | TISCI_MSG_VALUE_RM_RING_ASEL_VALID
    };
    struct tisci_msg_rm_ring_cfg_resp resp;
    int32_t rc = Sciclient_rmRingCfg(&req, &resp, TIMEOUT);
    if (rc)
        report_log('E', "PKTDMA: ring %u failed (%d)", id, rc);
    return rc == 0;
}

static void enqueue(Ring *ring, Packet *packet, const uint8_t *bytes, uint32_t length)
{
    /* Reset all descriptor fields the controller consumes. EPIB/PS are
     * RX outputs; TX's are zeroed once when the channel opens. */
    packet->info[0] = (1U << 30) | (1U << 29) | (4U << 22) | length;
    packet->info[1] = 0x3fff;
    packet->info[2] = ring->id;
    packet->info[3] = 0;
    packet->next = 0;
    if (ring == &rx) packet->ps[2] = 0; /* Never inherit a prior checksum verdict. */
    if (ring == &tx) {
        packet->info[2] |= 7U << 27;
        packet->info[3] = 1; /* directed port 1 */
    }
    packet->length = packet->original_length = length;
    packet->buffer = packet->original = (uintptr_t)bytes;
    ring->entries[ring->tail] = (uintptr_t)packet;
    ring->tail = (ring->tail + 1) % RING_SIZE;
    __asm__ volatile ("dsb sy" ::: "memory");
    REG(CSL_DMASS0_PKTDMA_RINGRT_BASE + ring->id * 0x2000U, 0x10) = 1;
}

static Packet *completion(Ring *ring)
{
    uintptr_t reverse = CSL_DMASS0_PKTDMA_RINGRT_BASE + ring->id * 0x2000U + 0x1000U;
    unsigned occupied = REG(reverse, 0x18) & 0xffff;
    if (!occupied)
        return NULL;
#ifdef NETBOOT_RTOS
    if (ring == &rx && occupied > stats.highWater)
        stats.highWater = occupied;
#endif
    __asm__ volatile ("dmb sy" ::: "memory");
    uintptr_t address = ring->entries[ring->head];
    ring->head = (ring->head + 1) % RING_SIZE;
    __asm__ volatile ("dmb sy" ::: "memory");
    REG(reverse, 0x10) = 0xff;
    return (Packet *)address;
}

static bool pair(uint32_t src, uint32_t dst)
{
    struct tisci_msg_rm_psil_pair_req req = {
        .nav_id = TISCI_DEV_DMASS0, .src_thread = src, .dst_thread = dst
    };
    return Sciclient_rmPsilPair(&req, TIMEOUT) == 0;
}

static void unpair(uint32_t src, uint32_t dst)
{
    struct tisci_msg_rm_psil_unpair_req req = {
        .nav_id = TISCI_DEV_DMASS0, .src_thread = src, .dst_thread = dst
    };
    Sciclient_rmPsilUnpair(&req, TIMEOUT);
}

static bool dma_open(void)
{
    struct tisci_msg_rm_udmap_tx_ch_cfg_req t = {
        .nav_id = DMA, .index = CHANNEL, .tx_supr_tdpkt = 1,
        .valid_params = TISCI_MSG_VALUE_RM_UDMAP_CH_PAUSE_ON_ERR_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_CH_TX_SUPR_TDPKT_VALID
    };
    struct tisci_msg_rm_udmap_rx_ch_cfg_req r = {
        .nav_id = DMA, .index = CHANNEL, .valid_params = TISCI_MSG_VALUE_RM_UDMAP_CH_PAUSE_ON_ERR_VALID
    };
    struct tisci_msg_rm_udmap_flow_cfg_req f = {
        .nav_id = DMA, .flow_index = RX_FLOW, .rx_einfo_present = 1, .rx_psinfo_present = 1,
        .rx_sop_offset = RX_PAD,
        .valid_params = TISCI_MSG_VALUE_RM_UDMAP_FLOW_SOP_OFFSET_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_FLOW_EINFO_PRESENT_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_FLOW_PSINFO_PRESENT_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_FLOW_ERROR_HANDLING_VALID
    };
    struct tisci_msg_rm_udmap_tx_ch_cfg_resp tr;
    struct tisci_msg_rm_udmap_rx_ch_cfg_resp rr;
    struct tisci_msg_rm_udmap_flow_cfg_resp fr;
    memset(&dma, 0, sizeof(dma));
    if (!ring_open(&tx, TX_RING, dma.tx) || !ring_open(&rx, RX_RING, dma.rx))
        return false;
    if (Sciclient_rmUdmapTxChCfg(&t, &tr, TIMEOUT)) {
        report_log('E', "PKTDMA: TX channel configuration failed");
        return false;
    }
    if (Sciclient_rmUdmapRxChCfg(&r, &rr, TIMEOUT)) {
        report_log('E', "PKTDMA: RX channel configuration failed");
        return false;
    }
    if (Sciclient_rmUdmapFlowCfg(&f, &fr, TIMEOUT)) {
        report_log('E', "PKTDMA: RX flow configuration failed");
        return false;
    }
    tx_paired = pair(0x1000 + CHANNEL, 0xc600);
    rx_paired = pair(0x4600, 0x9000 + CHANNEL);
    if (!tx_paired || !rx_paired) {
        report_log('E', "PKTDMA: PSI-L pairing failed (TX %u, RX %u)", tx_paired, rx_paired);
        return false;
    }
    borrowed = NULL;
    tx_pending = false;
    CacheP_wbInv(frames, sizeof(frames), CacheP_TYPE_ALLD);
    for (unsigned i = 0; i < RX_COUNT; ++i)
        enqueue(&rx, &dma.receive[i], frames[i], FRAME_SIZE);
    REG(TX_RT, PEER) = ENABLE;
    REG(TX_RT, 0) = ENABLE;
    REG(RX_RT, 0) = ENABLE;
    REG(RX_RT, PEER) = ENABLE;
    tx_failed = false;
    return true;
}

bool ethernet_open(uint8_t mac[6])
{
    uint32_t lo = REG(CSL_WKUP_CTRL_MMR0_CFG0_BASE, CSL_WKUP_CTRL_MMR_CFG0_MAC_ID0);
    uint32_t hi = REG(CSL_WKUP_CTRL_MMR0_CFG0_BASE, CSL_WKUP_CTRL_MMR_CFG0_MAC_ID1);
    mac[0] = hi >> 8;
    mac[1] = hi;
    for (unsigned i = 0; i < 4; ++i)
        mac[2 + i] = lo >> (24 - 8 * i);
    report_log('I', "MAC: %02x:%02x:%02x:%02x:%02x:%02x",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    if ((mac[0] & 1) || !(hi | lo)) {
        report_log('E', "Invalid MAC address");
        return false;
    }
    Pinmux_config(pins, PINMUX_DOMAIN_ID_MAIN);
    SOC_controlModuleUnlockMMR(SOC_DOMAIN_ID_MAIN, 1);
    REG(CSL_CTRL_MMR0_CFG0_BASE, CSL_MAIN_CTRL_MMR_CFG0_ENET1_CTRL) = 2;
    SOC_controlModuleLockMMR(SOC_DOMAIN_ID_MAIN, 1);
    if (SOC_moduleClockEnable(TISCI_DEV_CPSW0, 1) != SystemP_SUCCESS) {
        report_log('E', "CPSW clock unavailable");
        return false;
    }
    powered = true;
    uint32_t control;
    if (!link_up(&control))
        return false;
    dma_powered = SOC_moduleClockEnable(DMA, 1) == SystemP_SUCCESS;
    if (!dma_powered) {
        report_log('E', "PKTDMA clock unavailable");
        return false;
    }
    if (!dma_open())
        return false;
    REG(CPSW, 4) = (1U << 14) | (1U << 13) | 4; /* pad, remove CRC, host enable */
    REG(CPSW, 0x18) = 0;
    REG(HOST, 0x24) = REG(PORT1, 0x24) = FRAME_SIZE - RX_PAD;
    REG(HOST, 8) = RX_FLOW;
    REG(ALE, 8) = ENABLE | (1U << 30) | 16; /* clear and bypass lookup */
    REG(ALE, 0x40) = 3;
    REG(ALE, 0x134) = 1U << 15;
    REG(ALE, 0x44) = (1U << 11) | 3;
    REG(PORT1, 0x308) = mac[4] | mac[5] << 8;
    REG(PORT1, 0x30c) = __builtin_bswap32((hi << 16) | (lo >> 16));
    REG(MAC, 8) = 1;
    uint32_t start = milliseconds();
    while (REG(MAC, 8) & 1)
        if (milliseconds() - start >= 100) {
            report_log('E', "MAC reset timeout");
            return false;
        }
    REG(MAC, 0) = control;
    return true;
}

/* One TX descriptor. Reclaim it only when needed, so RX and SHA can run
 * immediately after the doorbell. Never overwrite an outstanding frame. */
static bool reclaim(void)
{
    if (tx_failed)
        return false;
    if (!tx_pending)
        return true;
    uint32_t t = stamp();
    Packet *done = completion(&tx);
    if (!done) {
        uint32_t start = milliseconds();
        do {
            done = completion(&tx);
        } while (!done && milliseconds() - start < 100);
        charge(&perf.tx_wait, t);
    }
    if (done == &dma.send) {
        tx_pending = false;
        return true;
    }
    tx_failed = true; /* Do not reuse an outstanding descriptor. */
    REG(TX_RT, 0) = 0;
    REG(TX_RT, PEER) = 0;
    __asm__ volatile ("dsb sy" ::: "memory");
    report_log('E', "PKTDMA: TX completion timeout");
    return false;
}

static void submit(uint8_t *frame, unsigned length)
{
    CacheP_wb(frame, length, CacheP_TYPE_ALLD);
    enqueue(&tx, &dma.send, frame, length);
    tx_pending = true;
}

bool ethernet_request(const uint8_t *frame, unsigned length)
{
    if (length < 60 || length > sizeof(request_frame) || !reclaim())
        return false;
    memcpy(request_frame, frame, length);
    submit(request_frame, length);
    return true;
}

bool ethernet_send(uint8_t frame[FRAME_SIZE], unsigned length)
{
    if (length > FRAME_SIZE || ((uintptr_t)frame & 127U) || !reclaim())
        return false;
    if (length < 60) {
        memset(frame + length, 0, 60 - length);
        length = 60;
    }
    submit(frame, length);
    return reclaim();
}

unsigned ethernet_receive(const uint8_t **frame, bool *udpVerified)
{
    *udpVerified = false;
#ifdef NETBOOT_RX_LAB
    RX_STAGE(RX_RING_IO);
#endif
    /* No CPU stores to frames after dma_open. Hold the descriptor until the
     * parser, HMAC and payload copy are finished, including on bad packets. */
    if (borrowed) {
        enqueue(&rx, borrowed, frames[borrowed - dma.receive], FRAME_SIZE);
        borrowed = NULL;
    }
    Packet *p = completion(&rx);
#ifdef NETBOOT_RTOS
    if (!p && pipeline_rx_wait())
        p = completion(&rx);
    if (p) ++stats.packets;
#endif
    if ((uintptr_t)p < (uintptr_t)dma.receive || (uintptr_t)p >= (uintptr_t)(dma.receive + RX_COUNT) ||
        ((uintptr_t)p - (uintptr_t)dma.receive) % sizeof(Packet))
        return 0;
    borrowed = p;
    unsigned length = p->info[0] & 0x3fffffU;
    if (!length || length > FRAME_SIZE - RX_PAD || (p->info[1] >> 28))
        return 0;
    uint8_t *base = frames[p - dma.receive];
    *udpVerified = cpswVerified(p->info[0], p->ps[2]);
#ifdef NETBOOT_RX_LAB
    RX_STAGE(RX_INVALIDATE);
#endif
    CacheP_inv(base, length + RX_PAD, CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    *frame = base + RX_PAD;
    return length;
}

void ethernet_close(void)
{
    if (!powered)
        return;
    if (tx_paired && tx_pending)
        reclaim();
    tx_pending = false;
    REG(MAC, 0) = 0;
    REG(ALE, 8) = 0;
    REG(CPSW, 4) = 0;
    if (rx_paired) {
        REG(RX_RT, PEER) = 0;
        REG(RX_RT, 0) = 0;
        unpair(0x4600, 0x9000 + CHANNEL);
    }
    if (tx_paired) {
        REG(TX_RT, 0) = 0;
        REG(TX_RT, PEER) = 0;
        unpair(0x1000 + CHANNEL, 0xc600);
    }
    if (dma_powered)
        SOC_moduleClockEnable(DMA, 0);
    rx_paired = tx_paired = powered = dma_powered = false;
    SOC_moduleClockEnable(TISCI_DEV_CPSW0, 0);
}
