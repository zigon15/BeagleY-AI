#pragma once

#include <stdbool.h>
#include <drivers/ipc_notify.h>
#include <kernel/dpl/SemaphoreP.h>
#include "mailbox.h"
#include "tickless.h"

/* IPC Notify is the doorbell, not the data transport. The DDR state also
 * handles a request that arrived before the other core installed its ISR. */
enum { VECTOR_CLIENT = 4 };
static SemaphoreP_Object doorbell;
static volatile bool notified;

static void vectorNotify(uint16_t core, uint16_t client, uint32_t value, void *args)
{
    (void)client;
    (void)args;
    if (core == CSL_CORE_ID_C75SS0_0 && value == DSP_READY) {
        SemaphoreP_post(&doorbell);
        return;
    }
    if ((core == CSL_CORE_ID_WKUP_R5FSS0_0 && value == REQUEST) ||
        (core == CSL_CORE_ID_C75SS0_0 && value == COMPLETE)) {
#if defined(BUILD_C75X)
        ticklessIpcInterrupt();
#endif
        notified = true;
        SemaphoreP_post(&doorbell);
    }
}

static bool vectorListen(void)
{
    return SemaphoreP_constructBinary(&doorbell, 0) == SystemP_SUCCESS &&
           IpcNotify_registerClient(VECTOR_CLIENT, vectorNotify, NULL) == SystemP_SUCCESS;
}
