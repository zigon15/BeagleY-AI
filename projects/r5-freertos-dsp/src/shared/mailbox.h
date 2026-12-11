#ifndef R5_DSP_MAILBOX_H
#define R5_DSP_MAILBOX_H

#include <stdint.h>

/* Reserved by this project's memory map; non-cacheable on both application cores. */
#define MAILBOX_ADDRESS 0xb0000000u
#define VECTOR_LENGTH 16u
enum { IDLE, REQUEST, COMPLETE };

struct mailbox {
    uint32_t state;
    uint32_t vector[VECTOR_LENGTH];
    uint32_t sum;
};

#define MAILBOX ((volatile struct mailbox *)(uintptr_t)MAILBOX_ADDRESS)

#endif
