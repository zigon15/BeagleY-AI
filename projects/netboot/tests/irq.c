#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <drivers/mmcsd/hw_include/v0/cslr_mmcsd.h>
#include <drivers/hw_include/intaggr/v0/cslr_intaggr.h>

#define HOST_IRQ
typedef int BaseType_t, StaticSemaphore_t;
typedef int *SemaphoreHandle_t;
typedef unsigned TaskHandle_t;
#define pdFALSE 0
#define pdMS_TO_TICKS(x) (x)
#define portYIELD_FROM_ISR(x) assert(x)
#define xTaskGetCurrentTaskHandle() current
#define xSemaphoreCreateBinaryStatic(p) (p)
static unsigned current = 1, routed, released, sleeping, sdPolls;
static bool lose, refuse;
static uint32_t occ[150];
static uint64_t registers[2][5];
static CSL_mmc_ctlcfgRegs sd;
#define MMC (&sd)
#define IA(v, reg) registers[(v)-44][CSL_INTAGGR_INTR_VINT_##reg(0)/8]
#define SYNC() ((void)0)
#define OCC(i) occ[i]

static BaseType_t xSemaphoreTake(SemaphoreHandle_t wake, unsigned ticks);
static void xSemaphoreGiveFromISR(SemaphoreHandle_t wake, BaseType_t *switchTask)
{
    *wake = 1;
    *switchTask = 1;
}
#include "../src/rtos/irq.c"

PipelineStats stats;
Accelerator hw = {.ready = true};
void report_log(char level, const char *s, ...) { assert(level == 'I' || (refuse && level == 'W')); }
void netboot_sd_poll(void) { ++sdPolls; }
uint64_t microseconds(void) { static uint64_t n; return ++n; }
void HwiP_Params_init(HwiP_Params *p) { memset(p, 0, sizeof(*p)); }
int32_t HwiP_construct(HwiP_Object *o, HwiP_Params *p)
{
    Event *e = p->args;
    assert(o == &e->hwi && p->callback == interrupt && !p->isPulse);
    assert(p->intNum == (e->source == SD_EVENT ? 162 : 68 + e->source));
    return 0;
}
void HwiP_destruct(HwiP_Object *o) { (void)o; }
int32_t Sciclient_rmIrqSet(const struct tisci_msg_rm_irq_set_req *r,
                           const struct tisci_msg_rm_irq_set_resp *resp, uint32_t timeout)
{
    if (refuse) return -1;
    assert(r->vint == 44 || r->vint == 45);
    assert(r->global_event == 529 + r->vint - 44);
    assert(r->src_index == (r->vint == 44 ? 0x1613 : 0x162b));
    ++routed;
    return 0;
}
int32_t Sciclient_rmIrqRelease(const struct tisci_msg_rm_irq_release_req *r, uint32_t timeout)
{
    assert(r->dst_host_irq == r->vint + 24);
    ++released;
    return 0;
}

static BaseType_t xSemaphoreTake(SemaphoreHandle_t wake, unsigned ticks)
{
    if (ticks) {
        Event *e = &events[current-1];
        assert(e->wake == wake && ticks == 2);
        ++sleeping;
        if (e->source == SD_EVENT) {
            assert(sd.NORMAL_INTR_SIG_ENA & XFER);
            sd.NORMAL_INTR_STS = XFER;
        } else {
            assert(IA(e->route.vint, ENABLE_SET) == 1);
            occ[e->ring] = 1;
        }
        if (!lose) interrupt(e);
    }
    int value = *wake;
    *wake = 0;
    return value;
}

int main(void)
{
    for (current = 1; current <= SOURCES; ++current)
        pipeline_register(current-1);
    pipeline_open();
    assert(routed == 2 && !pipeline_rx_wait());
    rtos_sd_wait();
    assert(sdPolls == 1);
    current = 1;
    occ[118] = 1; /* Completion between initial poll and IRQ arm. */
    assert(pipeline_rx_wait() && !sleeping);
    occ[118] = 0;
    assert(pipeline_rx_wait() && stats.irq[RX_EVENT] == 1);
    current = 2;
    pipeline_sha_wait();
    assert(stats.irq[SHA_EVENT] == 1 && occ[142]);
    current = 3;
    rtos_sd_wait();
    assert(stats.irq[SD_EVENT] == 1 && !(sd.NORMAL_INTR_SIG_ENA & XFER));
    lose = true;
    for (int i = 0; i < 3; ++i) {
        sd.NORMAL_INTR_STS = 0;
        rtos_sd_wait();
        assert(!(sd.NORMAL_INTR_SIG_ENA & XFER));
    }
    assert(!stats.routed[SD_EVENT] && stats.timeouts[SD_EVENT] == 3);
    current = 1;
    for (int i = 0; i < 6; ++i) {
        lose = !(i % 2);
        occ[118] = 0;
        assert(pipeline_rx_wait());
    }
    assert(stats.routed[RX_EVENT] && stats.timeouts[RX_EVENT] == 3);
    lose = true;
    for (int i = 0; i < 3; ++i) {
        occ[118] = 0;
        assert(pipeline_rx_wait());
    }
    assert(!pipeline_rx_wait() && stats.timeouts[RX_EVENT] == 6);
    pipeline_close();
    assert(released == routed && !pipeline_rx_wait());
    refuse = true;
    pipeline_open();
    assert(!pipeline_rx_wait() && !stats.routed[SHA_EVENT]);
    pipeline_close();
    useIrq = false;
    pipeline_open();
    assert(!pipeline_rx_wait() && !stats.routed[SD_EVENT]);
    pipeline_close();
    return 0;
}
