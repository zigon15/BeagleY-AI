/* Arm only on an empty ring. IRQ signals work, task owns descriptors.
 * Distinct static semaphores keep late IRQs out of the job notifications. */
#ifndef HOST_IRQ
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#endif
#include <drivers/soc.h>
#include <drivers/hw_include/intaggr/v0/cslr_intaggr.h>
#include <drivers/mmcsd/hw_include/v0/cslr_mmcsd.h>
#include <kernel/dpl/HwiP.h>
#include "pipeline.h"
#include "ethernet.h"
#include "sa3ul.h"
#include "update.h"

enum { TIMEOUT = 100000 };
typedef struct {
    HwiP_Object hwi;
    StaticSemaphore_t storage;
    SemaphoreHandle_t wake;
    struct tisci_msg_rm_irq_set_req route;
    unsigned source, ring, missed;
    TaskHandle_t worker;
    bool installed, mapped;
} Event;
static Event events[SOURCES];
bool useIrq = true;

#ifndef HOST_IRQ
#define IA(v, reg) (*(volatile uint64_t *)(uintptr_t)(CSL_DMASS0_INTAGGR_INTR_BASE + CSL_INTAGGR_INTR_VINT_##reg(v)))
#define MMC ((volatile CSL_mmc_ctlcfgRegs *)CSL_MMCSD1_CTL_CFG_BASE)
#define SYNC() __asm__ volatile ("dsb sy" ::: "memory")
#define OCC(ring) (*(volatile uint32_t *)(uintptr_t)(CSL_DMASS0_PKTDMA_RINGRT_BASE + (ring)*0x2000U + 0x1018U))
#endif
#define XFER CSL_MMC_CTLCFG_NORMAL_INTR_SIG_ENA_XFER_COMPLETE_MASK

static void mask(Event *e)
{
    if (e->source == SD_EVENT) {
        MMC->NORMAL_INTR_SIG_ENA &= (uint16_t)~XFER;
    } else {
        IA(e->route.vint, ENABLE_CLEAR) = 1;
        IA(e->route.vint, STATUS_CLEAR) = 1;
    }
    SYNC();
}

static void interrupt(void *arg)
{
    Event *e = arg;
    mask(e);
    ++stats.irq[e->source];
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(e->wake, &wake);
    portYIELD_FROM_ISR(wake);
}

static bool setup(Event *e, unsigned source, unsigned flow, unsigned irq)
{
    e->source = source;
    e->missed = 0;
    e->ring = 99 + flow;
    if (!e->wake)
        e->wake = xSemaphoreCreateBinaryStatic(&e->storage);
    if (!e->wake || e->mapped)
        return false;
    if (source != SD_EVENT) {
        /* WKUP host 36: VINT 44/45 -> VIM 68/69, SEVT 529/530.
         * PKTDMA completion OES is indexed by flow, not dual ring ID. */
        e->route = (struct tisci_msg_rm_irq_set_req) {
            .valid_params = TISCI_MSG_VALUE_RM_GLOBAL_EVENT_VALID |
                TISCI_MSG_VALUE_RM_DST_ID_VALID | TISCI_MSG_VALUE_RM_DST_HOST_IRQ_VALID |
                TISCI_MSG_VALUE_RM_IA_ID_VALID | TISCI_MSG_VALUE_RM_VINT_VALID |
                TISCI_MSG_VALUE_RM_VINT_STATUS_BIT_INDEX_VALID,
            .src_id = TISCI_DEV_DMASS0_INTAGGR_0, .src_index = 0x1600 + flow,
            .dst_id = TISCI_DEV_WKUP_R5FSS0_CORE0, .dst_host_irq = irq,
            .ia_id = TISCI_DEV_DMASS0_INTAGGR_0, .vint = 44 + source,
            .global_event = 529 + source, .vint_status_bit_index = 0,
            .secondary_host = TISCI_MSG_VALUE_RM_UNUSED_SECONDARY_HOST
        };
        struct tisci_msg_rm_irq_set_resp response;
        int rc = Sciclient_rmIrqSet(&e->route, &response, TIMEOUT);
        if (rc) {
            report_log('W', "IRQ %u route failed (%d); polling", irq, rc);
            return false;
        }
        e->mapped = true;
    }
    mask(e);
    HwiP_Params p;
    HwiP_Params_init(&p);
    p.intNum = irq;
    p.callback = interrupt;
    p.args = e;
    p.isPulse = 0;
    p.priority = 5;
    e->installed = HwiP_construct(&e->hwi, &p) == SystemP_SUCCESS;
    return e->installed;
}

void pipeline_open(void)
{
    stats = (PipelineStats){0};
    if (useIrq) {
        stats.routed[RX_EVENT] = setup(&events[RX_EVENT], RX_EVENT, 19, 68);
        stats.routed[SHA_EVENT] = hw.ready && setup(&events[SHA_EVENT], SHA_EVENT, SA3UL_RX_FLOW, 69);
#ifndef NETBOOT_RX_LAB
        stats.routed[SD_EVENT] = setup(&events[SD_EVENT], SD_EVENT, 0, 162);
#endif
    }
#ifdef NETBOOT_RX_LAB
    report_log('I', "Ethernet: %s, SHA: %s, SD disabled",
               stats.routed[RX_EVENT] ? "IRQ" : "polling",
               !hw.ready ? "software" : stats.routed[SHA_EVENT] ? "IRQ" : "polling");
#else
    report_log('I', "Ethernet: %s, SHA: %s, SD: %s",
               stats.routed[RX_EVENT] ? "IRQ" : "polling",
               !hw.ready ? "software" : stats.routed[SHA_EVENT] ? "IRQ" : "polling",
               stats.routed[SD_EVENT] ? "IRQ" : "polling");
#endif
}

void pipeline_close(void)
{
    for (unsigned i = 0; i < SOURCES; ++i) {
        Event *e = &events[i];
        if (e->installed) {
            mask(e);
            HwiP_destruct(&e->hwi);
            e->installed = false;
        }
        if (e->mapped) {
            struct tisci_msg_rm_irq_release_req req = {
                .valid_params = e->route.valid_params, .src_id = e->route.src_id,
                .src_index = e->route.src_index, .dst_id = e->route.dst_id,
                .dst_host_irq = e->route.dst_host_irq, .ia_id = e->route.ia_id,
                .vint = e->route.vint, .global_event = e->route.global_event,
                .vint_status_bit_index = 0, .secondary_host = e->route.secondary_host
            };
            e->mapped = Sciclient_rmIrqRelease(&req, TIMEOUT) != SystemP_SUCCESS;
        }
    }
}

void pipeline_register(unsigned source)
{
    events[source].worker = xTaskGetCurrentTaskHandle();
}

static bool ready(Event *e)
{
    if (e->source == SD_EVENT)
        return (MMC->NORMAL_INTR_STS & (XFER | CSL_MMC_CTLCFG_NORMAL_INTR_STS_ERROR_INTR_MASK)) != 0;
    return (OCC(e->ring) & 65535U) != 0;
}

static bool waitEvent(unsigned source)
{
    Event *e = &events[source];
    if (!e->installed || !stats.routed[source] || e->worker != xTaskGetCurrentTaskHandle())
        return false;
    xSemaphoreTake(e->wake, 0);
    if (source == SD_EVENT) {
        MMC->NORMAL_INTR_SIG_ENA |= XFER;
    } else {
        IA(e->route.vint, STATUS_CLEAR) = 1;
        IA(e->route.vint, ENABLE_SET) = 1;
    }
    SYNC();
    /* Recheck after arming: a completion racing the clear must not sleep. */
    if (!ready(e)) {
        ++stats.waits[source];
        uint64_t start = microseconds();
        BaseType_t woke = xSemaphoreTake(e->wake, pdMS_TO_TICKS(2));
        stats.waitUs[source] += microseconds() - start;
        /* Isolated races at the tick boundary should not permanently
         * disable an otherwise healthy route over a multi-GiB install. */
        if (woke) {
            e->missed = 0;
        } else if (ready(e)) {
            ++stats.timeouts[source];
            if (++e->missed >= 3) stats.routed[source] = false;
        }
    }
    mask(e);
    return true;
}

bool pipeline_rx_wait(void) { return waitEvent(RX_EVENT); }
void pipeline_sha_wait(void) { (void)waitEvent(SHA_EVENT); }
void rtos_sd_wait(void)
{
    /* During readback the manager owns MMC1 and the original overlapped
     * software verification loop can use the otherwise idle CPU. */
    if (events[SD_EVENT].worker != xTaskGetCurrentTaskHandle())
        netboot_sd_poll();
    else
        (void)waitEvent(SD_EVENT);
}
