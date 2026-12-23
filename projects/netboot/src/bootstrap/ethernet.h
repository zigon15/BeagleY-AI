#ifndef NETBOOT_ETHERNET_H
#define NETBOOT_ETHERNET_H

#include <stdbool.h>
#include <stdint.h>

#define FRAME_SIZE 1536
#ifdef NETBOOT_RTOS
#define RX_COUNT 512U
#else
#define RX_COUNT 26U
#endif
#define RX_PAD 6U  /* Align IPv4 and the payload after the 56-byte v4 header. */

/* CPPI5 host descriptor, EPIB present, four PS words in the descriptor.
 * J722S TRM figure 12-114: PS[2] must identify unfragmented IPv4 UDP,
 * no checksum error and the complete 0xffff sum. */
static inline bool cpswVerified(uint32_t info, uint32_t status)
{
    const uint32_t layout = (1U << 30) | (1U << 29) | (4U << 22);
    return (info & ~0x3fffffU) == layout && status == ((1U << 20) | 0xffffU);
}

uint64_t microseconds(void);
bool ethernet_open(uint8_t mac[6]);
void ethernet_close(void);
/* Data requests are copied into a private DMA frame. Control traffic waits
 * for completion. Borrowed RX frames are valid until the next receive. */
bool ethernet_request(const uint8_t *frame, unsigned length);
bool ethernet_send(uint8_t frame[FRAME_SIZE], unsigned length);
/* The checksum verdict belongs only to the frame returned by this call. */
unsigned ethernet_receive(const uint8_t **frame, bool *udpVerified);
uint32_t milliseconds(void);

#endif
