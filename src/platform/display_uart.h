#pragma once
#include "display/warnings.h"
#include "rtosprint.h"
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/SemaphoreP.h>

/* The low-priority UART task owns the prompt. Leave the same interrupt-driven
 * read outstanding across timeouts, including while restoring an edited line. */
static inline void displayWaitForInput(SemaphoreP_Object *rx, const DisplayChannel *channel,
                                       const char *prompt, const char *line, unsigned left)
{
    static DisplayWarnings reader;
    int32_t status;
    do {
        status = SemaphoreP_pend(rx,ClockP_usecToTicks(250000));
        char text[DISPLAY_WARNING_BYTES];
        if (displayWarning(&reader,channel,(uint32_t)(ClockP_getTimeUsec()/1000),text)) {
            if (left)
                rtosPrintf("\r\n%s%s%s\033[%uD",text,prompt,line,left);
            else
                rtosPrintf("\r\n%s%s%s",text,prompt,line);
        }
    } while (status != SystemP_SUCCESS);
}
