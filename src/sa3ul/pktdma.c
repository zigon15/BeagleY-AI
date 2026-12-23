/* One asynchronous SHA-256 packet at a time. The HSM's channels and the
 * engine enable registers belong to system firmware and are never touched. */
#include <drivers/soc.h>
#include <drivers/hw_include/j722s/csl_soc_isc.h>
#include <drivers/sciclient/include/tisci/j722s/tisci_resasg_types.h>
#include <drivers/udma/v0/hw_include/lcdma_ringacc/cslr_lcdma_ringacc.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/HwiP.h>
#include "packet.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#endif

#define REG(base, off) (*(volatile uint32_t *)((uintptr_t)(base) + (off)))
#define DMA TISCI_DEV_DMASS0_PKTDMA_0
enum { TX_CHANNEL = 27, RX_CHANNEL = 20 };
#define TX_RT (CSL_DMASS0_PKTDMA_TCHANRT_BASE + TX_CHANNEL * 0x1000U)
#define RX_RT(i) (CSL_DMASS0_PKTDMA_RCHANRT_BASE + (RX_CHANNEL + (i)) * 0x1000U)
#define ENABLE (1U << 31)
#define ENGINE_STATUS (CSL_SA3_SS0_REGS_BASE + 8U)
#define CACHE_CONTROL (CSL_SA3_SS0_REGS_BASE + 0x100U)
#define CACHE_SC_ID (CSL_SA3_SS0_REGS_BASE + 0x108U)
#define CACHE_MISSES (CSL_SA3_SS0_REGS_BASE + 0x10cU)
#define CREDENTIALS(ring) (CSL_DMASS0_PKTDMA_CRED_BASE + CSL_LCDMA_RINGACC_CRED_RING_CRED(ring))
enum { PEER = 0x220, SCI_TIMEOUT = 100000, DMA_TIMEOUT_MS = 250 };

DmaRegion dma __attribute__((section(".sha_dma"), aligned(128)));
/* MCU+ SA3UL main-domain PSI-L endpoints. Only request pairs through
 * TISCI; never take over an existing pair or change ring credentials. */
static const struct { uint32_t src, dst; } links[] = {
    {0x1000 + TX_CHANNEL, 0xf500}, {0x7504, 0x9000 + RX_CHANNEL}, {0x7505, 0x9001 + RX_CHANNEL}
};
static unsigned paired;
static unsigned nextRx[2];
static uint32_t started;

/* The SDK's Thumb data abort handler skips one 16-bit instruction. Restrict
 * recovery to the narrow load of read-only diagnostic values. No writes
 * to SA3UL control, counter or DMA credential registers. */
static volatile uint32_t probing;
static volatile bool denied;
static volatile uint32_t faultStatus;
bool shaProbeAbort(uint32_t addr, uint32_t status, uint32_t write, uint32_t spsr)
{
    if (probing && addr == probing && !write && (spsr & 0x20)) {
        faultStatus = status;
        denied = true;
        return true;
    }
    return false;
}

static RegisterRead readRegister(uint32_t address, bool credential)
{
    uint32_t value = 0;
    denied = false;
    faultStatus = 0;
    probing = address;
    __asm__ volatile ("ldr.n %0, [%1]" : "+l"(value) : "l"(address) : "memory");
    probing = 0;
    return (RegisterRead){value, faultStatus, classifyRead(value, denied, credential)};
}

void readCacheStatus(void)
{
    /* TI CP_ACE base control MMR. Counters are shared with system firmware. */
    hw.cacheCtrl = readRegister(CACHE_CONTROL, false);
    hw.cacheId = readRegister(CACHE_SC_ID, false);
    hw.cacheMiss = readRegister(CACHE_MISSES, false);
}

static void checkAssignments(void)
{
    /* TISCI returns ranges for this client, not PRIV/PRIVID. In particular
     * a valid assignment does not establish the packet security attributes. */
    static const struct { uint8_t subtype, index; } resources[] = {
        {TISCI_RESASG_SUBTYPE_PKTDMA_SAUL_TX_0_CHAN, TX_CHANNEL},
        {TISCI_RESASG_SUBTYPE_PKTDMA_SAUL_RX_0_CHAN, RX_CHANNEL},
        {TISCI_RESASG_SUBTYPE_PKTDMA_SAUL_RX_1_CHAN, RX_CHANNEL + 1},
        {TISCI_RESASG_SUBTYPE_PKTDMA_RING_SAUL_TX_0_CHAN, TX_RING},
        {TISCI_RESASG_SUBTYPE_PKTDMA_RING_SAUL_RX_0_CHAN, RX_RING},
        {TISCI_RESASG_SUBTYPE_PKTDMA_RING_SAUL_RX_1_CHAN, BULK_RING},
        {TISCI_RESASG_SUBTYPE_PKTDMA_FLOW_SAUL_RX_0_CHAN, RX_FLOW},
        {TISCI_RESASG_SUBTYPE_PKTDMA_FLOW_SAUL_RX_1_CHAN, BULK_FLOW}
    };
    hw.queried = hw.assigned = 0;
    for (unsigned i = 0; i < sizeof(resources) / sizeof(resources[0]); ++i) {
        struct tisci_msg_rm_get_resource_range_req req = {
            .type = DMA, .subtype = resources[i].subtype,
            .secondary_host = TISCI_MSG_VALUE_RM_UNUSED_SECONDARY_HOST
        };
        struct tisci_msg_rm_get_resource_range_resp resp = {0};
        if (Sciclient_rmGetResourceRange(&req, &resp, SCI_TIMEOUT))
            continue;
        hw.queried |= 1U << i;
        unsigned index = resources[i].index;
        if (index - resp.range_start < resp.range_num ||
            index - resp.range_start_sec < resp.range_num_sec)
            hw.assigned |= 1U << i;
    }
}

void syncContext(Context *sc, bool before)
{
    if (before)
        CacheP_wbInv(sc, sizeof(*sc), CacheP_TYPE_ALLD);
    else
        CacheP_inv(sc, sizeof(*sc), CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
}

static bool readCredentials(void)
{
    /* J722S TRM, DMASS0_PKTDMA_0 CRED: indexed by flow ring, not channel.
     * These describe DMA memory transactions, not an observed PSI-L header. */
    hw.txCred = readRegister(CREDENTIALS(TX_RING), true);
    hw.rxCred = readRegister(CREDENTIALS(RX_RING), true);
    const uint32_t fallback = CSL_ISC_WKUP_R5FSS0_CPU0_RMST_DEFAULT_PRIV_ID << 16;
    if (hw.txCred.state == REG_RESERVED ||
        !contextAttributes(hw.txCred.state == REG_OK ? hw.txCred.value : fallback, &hw.attributes)) {
        hw.stage = "unsupported TX ring security attributes";
        return false;
    }
    return true;
}

static bool ring(unsigned id, uint64_t *memory)
{
    struct tisci_msg_rm_ring_cfg_req req = {
        .nav_id = DMA, .index = id, .addr_lo = (uintptr_t)memory, .count = COUNT,
        .mode = TISCI_MSG_VALUE_RM_RING_MODE_RING, .size = TISCI_MSG_VALUE_RM_RING_SIZE_8B,
        .valid_params = TISCI_MSG_VALUE_RM_RING_ADDR_LO_VALID | TISCI_MSG_VALUE_RM_RING_ADDR_HI_VALID |
                        TISCI_MSG_VALUE_RM_RING_COUNT_VALID | TISCI_MSG_VALUE_RM_RING_MODE_VALID |
                        TISCI_MSG_VALUE_RM_RING_SIZE_VALID | TISCI_MSG_VALUE_RM_RING_ASEL_VALID
    };
    struct tisci_msg_rm_ring_cfg_resp resp;
    hw.stage = id == TX_RING ? "TX ring 83" : id == RX_RING ? "RX ring 134" : "RX ring 135";
    hw.rc = Sciclient_rmRingCfg(&req, &resp, SCI_TIMEOUT);
    return hw.rc == SystemP_SUCCESS;
}

static bool configureFlow(unsigned index)
{
    struct tisci_msg_rm_udmap_flow_cfg_req flow = {
        .nav_id = DMA, .flow_index = index, .rx_einfo_present = 1, .rx_psinfo_present = 1,
        .rx_error_handling = 1,
        .valid_params = TISCI_MSG_VALUE_RM_UDMAP_FLOW_EINFO_PRESENT_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_FLOW_PSINFO_PRESENT_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_FLOW_ERROR_HANDLING_VALID
    };
    struct tisci_msg_rm_udmap_flow_cfg_resp fr;
    hw.stage = index == RX_FLOW ? "RX flow 35" : "RX flow 36";
    hw.rc = Sciclient_rmUdmapFlowCfg(&flow, &fr, SCI_TIMEOUT);
    return hw.rc == SystemP_SUCCESS;
}

static bool channels(void)
{
    struct tisci_msg_rm_udmap_tx_ch_cfg_req tx = {
        .nav_id = DMA, .index = TX_CHANNEL, .tx_supr_tdpkt = 1,
        .valid_params = TISCI_MSG_VALUE_RM_UDMAP_CH_PAUSE_ON_ERR_VALID |
                        TISCI_MSG_VALUE_RM_UDMAP_CH_TX_SUPR_TDPKT_VALID
    };
    struct tisci_msg_rm_udmap_tx_ch_cfg_resp tr;
    hw.stage = "TX channel 27";
    hw.rc = Sciclient_rmUdmapTxChCfg(&tx, &tr, SCI_TIMEOUT);
    if (hw.rc)
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        struct tisci_msg_rm_udmap_rx_ch_cfg_req rx = {
            .nav_id = DMA, .index = RX_CHANNEL + i,
            .valid_params = TISCI_MSG_VALUE_RM_UDMAP_CH_PAUSE_ON_ERR_VALID
        };
        struct tisci_msg_rm_udmap_rx_ch_cfg_resp rr;
        hw.stage = i ? "RX channel 21" : "RX channel 20";
        hw.rc = Sciclient_rmUdmapRxChCfg(&rx, &rr, SCI_TIMEOUT);
        if (hw.rc)
            return false;
    }
    return configureFlow(RX_FLOW);
}

void stopAccelerator(void)
{
    if (hw.ready) {
        REG(TX_RT, 0) = 0;
        REG(TX_RT, PEER) = 0;
        for (unsigned i = 0; i < 2; ++i) {
            REG(RX_RT(i), PEER) = 0;
            REG(RX_RT(i), 0) = 0;
        }
        __asm__ volatile ("dsb sy" ::: "memory");
        hw.ready = false;
    }
    while (paired) {
        unsigned i = --paired;
        struct tisci_msg_rm_psil_unpair_req req = {
            .nav_id = TISCI_DEV_DMASS0, .src_thread = links[i].src, .dst_thread = links[i].dst
        };
        if (Sciclient_rmPsilUnpair(&req, SCI_TIMEOUT))
            hw.quarantined = true;
    }
}

bool dmaOpen(void)
{
    hw.rc = 0;
    hw.stage = "engine status unavailable";
    RegisterRead status = readRegister(ENGINE_STATUS, false);
    hw.engines = status.value;
    if (status.state != REG_OK)
        return false;
    hw.stage = "authentication engine disabled";
    if (!(hw.engines & 2U))
        return false;
    /* Follow SOC_moduleClockEnable's startup sequence with bounded SCI calls.
     * Do not disturb a running controller or reset the shared SA subsystem. */
    hw.stage = "PKTDMA state";
    uint32_t state, resets, losses;
    hw.rc = Sciclient_pmGetModuleState(DMA, &state, &resets, &losses, SCI_TIMEOUT);
    if (hw.rc)
        return false;
    if (state == TISCI_MSG_VALUE_DEVICE_HW_STATE_OFF) {
        hw.stage = "PKTDMA clock";
        hw.rc = Sciclient_pmSetModuleState(DMA, TISCI_MSG_VALUE_DEVICE_SW_STATE_ON,
                                           TISCI_MSG_FLAG_AOP | TISCI_MSG_FLAG_DEVICE_RESET_ISO,
                                           SCI_TIMEOUT);
        if (hw.rc)
            return false;
        hw.stage = "PKTDMA reset release";
        hw.rc = Sciclient_pmSetModuleRst(DMA, 0, SCI_TIMEOUT);
        if (hw.rc)
            return false;
    } else if (state != TISCI_MSG_VALUE_DEVICE_HW_STATE_ON || resets) {
        hw.stage = "PKTDMA in transition or reset";
        return false;
    }
    checkAssignments();
    if (hw.assigned != 0xff) {
        hw.stage = "MAIN SAUL resources not assigned";
        return false;
    }
    if ((REG(TX_RT, 0) | REG(RX_RT(0), 0) | REG(RX_RT(1), 0)) & ENABLE) {
        hw.stage = "MAIN SAUL channels busy";
        return false;
    }
    /* No context memory is touched until an ID is allocated. Retired and
     * immutable slots may survive a clean ring close/open. */
    memset(dma.send, 0, sizeof(dma.send));
    memset(dma.receive, 0, sizeof(dma.receive));
    memset(dma.bulkReceive, 0, sizeof(dma.bulkReceive));
    if (!ring(TX_RING, dma.send) || !ring(RX_RING, dma.receive) || !channels())
        return false;
    hw.defaultRxRc = -1;
#ifndef SA3UL_BOOT
    /* Production uses explicit flow 35, without diagnostic CRED reads. */
    if (!readCredentials())
        return false;
    /* Only the lab exercises the second egress channel's default flow. */
    if (ring(BULK_RING, dma.bulkReceive) && configureFlow(BULK_FLOW))
        hw.defaultRxRc = 0;
    else
        hw.defaultRxRc = hw.rc;
    hw.rc = 0;
#endif
    nextRx[0] = nextRx[1] = 0;
    static const char *const stages[] = {"pair TX0", "pair RX0", "pair RX1"};
    for (; paired < 3; ++paired) {
        struct tisci_msg_rm_psil_pair_req req = {
            .nav_id = TISCI_DEV_DMASS0, .src_thread = links[paired].src, .dst_thread = links[paired].dst
        };
        hw.stage = stages[paired];
        hw.rc = Sciclient_rmPsilPair(&req, SCI_TIMEOUT);
        if (hw.rc) {
            stopAccelerator();
            return false;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        REG(RX_RT(i), 0) = ENABLE;
        REG(RX_RT(i), PEER) = ENABLE;
    }
    REG(TX_RT, PEER) = ENABLE;
    REG(TX_RT, 0) = ENABLE;
    hw.stage = "DMA configured";
    hw.ready = true;
    return true;
}

static uintptr_t ringBase(unsigned id)
{
    return CSL_DMASS0_PKTDMA_RINGRT_BASE + id * 0x2000U;
}

void dmaSubmit(unsigned index, uint32_t bytes)
{
    bool bulk = trace.options & DEFAULT_ROUTE;
    uint64_t *receive = bulk ? dma.bulkReceive : dma.receive;
    if (hw.source != hw.destination)
        CacheP_wb(hw.source, bytes, CacheP_TYPE_ALLD);
#ifdef NETBOOT_RTOS
    if (hw.destination != hashOutput() && !stream_dma(hw.destination, bytes))
#endif
        CacheP_wbInv(hw.destination, bytes, CacheP_TYPE_ALLD);
    receive[nextRx[bulk]] = (uintptr_t)&dma.rx;
    dma.send[index] = (uintptr_t)&dma.tx;
    started = ClockP_getTicks();
    __asm__ volatile ("dsb sy" ::: "memory");
    REG(ringBase(bulk ? BULK_RING : RX_RING), 0x10) = 1;
    REG(ringBase(TX_RING), 0x10) = 1;
}

/* Check both halves of each configured ring after a rejected packet. */
bool dmaIdle(void)
{
    uint32_t start = ClockP_getTicks();
    __asm__ volatile ("dsb sy" ::: "memory");
    do {
        uint32_t occupancy = REG(ringBase(TX_RING), 0x18) | REG(ringBase(TX_RING), 0x1018) |
                             REG(ringBase(RX_RING), 0x18) | REG(ringBase(RX_RING), 0x1018);
        if (!hw.defaultRxRc)
            occupancy |= REG(ringBase(BULK_RING), 0x18) | REG(ringBase(BULK_RING), 0x1018);
        if (!(occupancy & 0xffffU))
            return true;
    } while (ClockP_getTicks() - start < 5);
    return false;
}

bool dmaCollect(unsigned index, uint32_t bytes)
{
    bool bulk = trace.options & DEFAULT_ROUTE;
    uint64_t *receive = bulk ? dma.bulkReceive : dma.receive;
    uintptr_t tx = ringBase(TX_RING) + 0x1000;
    uintptr_t rx = ringBase(bulk ? BULK_RING : RX_RING) + 0x1000;
    for (;;) {
        hw.tx = REG(tx, 0x18) & 0xffff;
        hw.rx = REG(rx, 0x18) & 0xffff;
        if (hw.tx && hw.rx)
            break;
#ifdef NETBOOT_RTOS
        if (!hw.rx)
            pipeline_sha_wait();
#endif
        if (ClockP_getTicks() - started >= DMA_TIMEOUT_MS) {
            hw.stage = "DMA completion timeout";
            return false;
        }
    }
    __asm__ volatile ("dmb sy" ::: "memory");
    if (hw.tx != 1 || hw.rx != 1 || dma.send[index] != (uintptr_t)&dma.tx ||
        receive[nextRx[bulk]] != (uintptr_t)&dma.rx) {
        hw.stage = "unexpected DMA completion";
        return false;
    }
    __asm__ volatile ("dmb sy" ::: "memory");
    REG(tx, 0x10) = 0xff;
    REG(rx, 0x10) = 0xff;
    nextRx[bulk] = (nextRx[bulk] + 1) % COUNT;
#ifdef NETBOOT_RTOS
    if (hw.destination != hashOutput() && !stream_dma(hw.destination, bytes))
#endif
        CacheP_inv(hw.destination, bytes, CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    return true;
}
