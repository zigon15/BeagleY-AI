#include "ipc.h"
#include <drivers/ipc_notify.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/SemaphoreP.h>
#include "FreeRTOS.h"
#include "task.h"

#ifdef BUILD_MCU_R5
#define PEER CSL_CORE_ID_WKUP_R5FSS0_0
#else
#define PEER CSL_CORE_ID_MCU_R5FSS0_0
#endif
enum { FRAME_CLIENT = 4, FRAME_WAKE = 1, MONITOR_WAKE = 2, CAMERA_WAKE = 3 };
static SemaphoreP_Object doorbell;

static void wake(uint16_t core, uint16_t client, uint32_t value, void *args)
{
    (void)client;
    (void)args;
    if (core != PEER)
        return;
    if (value == MONITOR_WAKE)
        monitorWake();
#ifdef BUILD_MCU_R5
    else if (value == CAMERA_WAKE)
        cameraWake();
#endif
    else
        SemaphoreP_post(&doorbell);
}

void notifyCamera(void)
{
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)IpcNotify_sendMsg(PEER,FRAME_CLIENT,CAMERA_WAKE,0);
}

void notifyAi(void)
{
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)IpcNotify_sendMsg(CSL_CORE_ID_C75SS0_0,AI_CLIENT,0,0);
}

bool listenForFrames(void)
{
    return SemaphoreP_constructBinary(&doorbell, 0) == SystemP_SUCCESS &&
           IpcNotify_registerClient(FRAME_CLIENT, wake, NULL) == SystemP_SUCCESS;
}

void notifyPeer(void)
{
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)IpcNotify_sendMsg(PEER, FRAME_CLIENT, FRAME_WAKE, 0);
}

void notifyMonitor(void)
{
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)IpcNotify_sendMsg(PEER, FRAME_CLIENT, MONITOR_WAKE, 0);
}

void waitForInit(void)
{
    while (MAILBOX->initRequest == MAILBOX->initDone)
        SemaphoreP_pend(&doorbell, pdMS_TO_TICKS(200));
    barrier();
}

bool waitForSequence(volatile uint32_t *counter, uint32_t sequence)
{
    /* The peer can advance by multiple batches before we wake. Outstanding
     * tickets are bounded by the ring size, even across uint32_t wrap. */
    TickType_t start = xTaskGetTickCount();
    while (!sequenceReached(*counter,sequence)) {
        if (MAILBOX->state > RUNNING || MAILBOX->initRequest != MAILBOX->initDone ||
            xTaskGetTickCount() - start >= pdMS_TO_TICKS(2000))
            return false;
        SemaphoreP_pend(&doorbell, ClockP_usecToTicks(10000));
    }
    barrier();
    return true;
}
