#include "sample.h"
#include "segment.h"
#include "network.h"
#include "gtc_time.h"
#include "FreeRTOS.h"
#include "task.h"

void sampleWorker(void)
{
    Inference engine = {.cached={0xd0000000,0xd4000000},.uncached={0xd4000000,0xdc000000}};
    ModelDescriptor model = {.network=(void *)NET_BASE,.io=(void *)IO_BASE,
        .networkBytes=4362068,.ioBytes=378392,.width=512,.height=512,.outWidth=128,.outHeight=128};
    uint32_t stage, hz = gtcFrequency();
    if (!hz || networkOpen(&engine,&model,&stage)) return;
    MAILBOX->state = 1;
    bool initial = true;
    for (;;) {
        uint32_t ticket = MAILBOX->request;
        if (!initial && ticket == MAILBOX->done) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        unsigned matches = 0;
        uint64_t ticks = 0;
        for (unsigned i = 0; i <= AI_TRIALS; ++i) {
            prepareBars(networkInput(&engine));
            uint32_t start = gtcLow();
            if (networkRun(&engine)) return;
            uint32_t elapsed = gtcLow()-start;
            uint32_t hash = maskChecksum(networkOutput(&engine,0));
            MAILBOX->lastUs = gtcToUsec(elapsed,hz);
            MAILBOX->signature = hash;
            if (i) {
                ticks += elapsed;
                if (hash == AI_BAR_CHECKSUM) ++matches;
                else ++MAILBOX->errors;
                ++MAILBOX->count;
            }
            yieldToMonitor();
        }
        MAILBOX->matches = matches;
        MAILBOX->benchUs = gtcToUsec(ticks,hz);
        barrier();
        MAILBOX->done = ticket;
        initial = false;
    }
}
